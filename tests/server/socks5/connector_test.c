#include "server/socks5/connector.h"
#include "support/test_main.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "common/netutil.h"
#include "server/access/metrics.h"
#include "server/access/settings.h"

struct fixture {
    struct connector connector;
    struct connector_env env;
    struct settings *settings;
    struct dest_listeners listeners;
    enum connector_status status;
    size_t selector_baseline;
    unsigned closes;
    unsigned timeouts;
};

static void writable(struct selector_key *key) {
    struct fixture *f = key->data;
    ck_assert_int_eq(key->fd, f->connector.fd);
    f->status = connector_on_writable(&f->connector);
}

static void timed_out(struct selector_key *key) {
    struct fixture *f = key->data;
    ck_assert_int_eq(key->fd, f->connector.fd);
    f->timeouts++;
    f->status = connector_on_timeout(&f->connector);
}

static void closed(struct selector_key *key) {
    struct fixture *f = key->data;
    ck_assert_int_eq(close(key->fd), 0);
    metrics_fd_closed(f->env.metrics);
    f->closes++;
}

static const fd_handler handler = {
    .handle_write = writable,
    .handle_close = closed,
    .handle_timeout = timed_out,
};

static void init(struct fixture *f, bool allow_loopback) {
    *f = (struct fixture){0};
    struct timespec start = {0};
    f->settings = settings_new();
    ck_assert_ptr_nonnull(f->settings);
    if (allow_loopback) {
        ck_assert_int_eq(settings_set(f->settings, SETTING_ALLOW_LOOPBACK, "on", 2), SETTINGS_OK);
    }
    ck_assert_int_eq(settings_set(f->settings, SETTING_CONNECT_TIMEOUT, "1", 1), SETTINGS_OK);
    f->env = (struct connector_env){
        .selector = selector_new(4),
        .handler = &handler,
        .data = f,
        .listeners = &f->listeners,
        .settings = f->settings,
        .metrics = metrics_new(&start),
    };
    ck_assert_ptr_nonnull(f->env.selector);
    ck_assert_ptr_nonnull(f->env.metrics);
    f->selector_baseline = selector_count(f->env.selector);
}

static void finish(struct fixture *f) {
    connector_release(&f->connector);
    connector_release(&f->connector);
    ck_assert_uint_eq(selector_count(f->env.selector), f->selector_baseline);
    selector_destroy(f->env.selector);
    metrics_free(f->env.metrics);
    settings_free(f->settings);
}

static uint64_t metric(struct fixture *f, const char *name) {
    struct metric_value values[METRICS_COUNT];
    const struct timespec now = {0};
    ck_assert_uint_eq(metrics_snapshot(f->env.metrics, &now, values), METRICS_COUNT);
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        if (strcmp(values[i].name, name) == 0) {
            return values[i].value;
        }
    }
    ck_abort_msg("Unknown metric %s", name);
    return 0;
}

static int local_socket(struct sockaddr_in *address, bool listening) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    ck_assert_int_ge(fd, 0);
    struct sockaddr_storage bound;
    socklen_t len;
    ck_assert(netutil_parse_ip("127.0.0.1", 0, &bound, &len));
    ck_assert_int_eq(bind(fd, (const struct sockaddr *)&bound, len), 0);
    len = sizeof(*address);
    ck_assert_int_eq(getsockname(fd, (struct sockaddr *)address, &len), 0);
    if (listening) {
        ck_assert_int_eq(listen(fd, 8), 0);
    }
    return fd;
}

static void refused_address(struct sockaddr_in *address) {
    int fd = local_socket(address, false);
    /* A reserved port can time out on Darwin until the bound socket closes. */
    ck_assert_int_eq(close(fd), 0);
}

static struct addrinfo *candidate(const char *address, uint16_t port) {
    const struct addrinfo hints = {.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV,
                                   .ai_socktype = SOCK_STREAM};
    char text[6];
    int n = snprintf(text, sizeof(text), "%u", (unsigned)port);
    ck_assert_int_gt(n, 0);
    ck_assert_uint_lt((size_t)n, sizeof(text));
    struct addrinfo *result;
    ck_assert_int_eq(getaddrinfo(address, text, &hints, &result), 0);
    ck_assert_ptr_null(result->ai_next);
    return result;
}

static void drive(struct fixture *f) {
    for (unsigned i = 0; f->status == CONNECTOR_PENDING && i < 12; i++) {
        ck_assert_int_eq(selector_select(f->env.selector), SELECTOR_SUCCESS);
    }
    ck_assert_int_ne(f->status, CONNECTOR_PENDING);
}

/* FR-007, FR-013, FR-016 */
START_TEST(reply_codes_and_final_failure_priority) {
    static const struct {
        int error;
        enum socks5_reply reply;
    } cases[] = {
        {ENETUNREACH, SOCKS5_REPLY_NETWORK_UNREACHABLE},
        {EHOSTUNREACH, SOCKS5_REPLY_HOST_UNREACHABLE},
        {ECONNREFUSED, SOCKS5_REPLY_CONNECTION_REFUSED},
        {ETIMEDOUT, SOCKS5_REPLY_TTL_EXPIRED},
        {EAFNOSUPPORT, SOCKS5_REPLY_GENERAL_FAILURE},
        {EMFILE, SOCKS5_REPLY_GENERAL_FAILURE},
        {0, SOCKS5_REPLY_GENERAL_FAILURE},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        ck_assert_int_eq(connector_reply_from_errno(cases[i].error), cases[i].reply);
    }
    struct connector_tally tally = {.invalid = 1};
    ck_assert_int_eq(connector_failure_reply(&tally), SOCKS5_REPLY_GENERAL_FAILURE);
    tally.denied = 1;
    ck_assert_int_eq(connector_failure_reply(&tally), SOCKS5_REPLY_NOT_ALLOWED);
    tally.attempts = 2;
    tally.last_error = ETIMEDOUT;
    ck_assert_int_eq(connector_failure_reply(&tally), SOCKS5_REPLY_TTL_EXPIRED);
    tally.any_refused = true;
    ck_assert_int_eq(connector_failure_reply(&tally), SOCKS5_REPLY_CONNECTION_REFUSED);
}
END_TEST

/* C-005, FR-006, FR-021, NFR-017 */
START_TEST(single_address_hands_off_a_registered_nonblocking_socket) {
    struct fixture f;
    init(&f, true);
    struct sockaddr_in addr;
    int listener = local_socket(&addr, true);
    connector_init_address(&f.connector, &f.env, (const struct sockaddr *)&addr, sizeof(addr));
    f.status = connector_start(&f.connector);
    drive(&f);
    ck_assert_int_eq(f.status, CONNECTOR_CONNECTED);
    ck_assert_uint_eq(f.connector.tally.attempts, 1);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 1);
    ck_assert_uint_eq(metric(&f, "connect_fallbacks"), 0);

    int fd = connector_take_fd(&f.connector);
    ck_assert_int_ge(fd, 0);
    ck_assert_int_eq(connector_take_fd(&f.connector), -1);
    int flags = fcntl(fd, F_GETFL);
    ck_assert_int_ge(flags, 0);
    ck_assert(flags & O_NONBLOCK);
    flags = fcntl(fd, F_GETFD);
    ck_assert_int_ge(flags, 0);
    ck_assert(flags & FD_CLOEXEC);
    connector_release(&f.connector);
    ck_assert_uint_eq(selector_count(f.env.selector), f.selector_baseline + 1);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 1);
    ck_assert_int_eq(selector_unregister_fd(f.env.selector, fd), SELECTOR_SUCCESS);
    ck_assert_uint_eq(f.closes, 1);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 0);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

/* FR-006, FR-007, FR-013, FR-021, NFR-008, NFR-017 */
START_TEST(filtered_timeout_refused_and_open_candidates_are_sequential) {
    struct fixture f;
    init(&f, true);
    struct sockaddr_in open, refused;
    int listener = local_socket(&open, true);
    refused_address(&refused);
    struct addrinfo *list = candidate("::ffff:0.0.0.0", 80);
    list->ai_next = candidate("127.0.0.1", ntohs(open.sin_port));
    list->ai_next->ai_next = candidate("127.0.0.1", ntohs(refused.sin_port));
    list->ai_next->ai_next->ai_next = candidate("::ffff:127.0.0.1", ntohs(open.sin_port));

    connector_init_list(&f.connector, &f.env, list);
    f.status = connector_start(&f.connector);
    ck_assert_int_eq(f.status, CONNECTOR_PENDING);
    ck_assert_uint_eq(f.connector.tally.invalid, 1);
    ck_assert_uint_eq(selector_count(f.env.selector), f.selector_baseline + 1);
    /* Suppress writable readiness so the real selector drives the timeout deterministically. */
    ck_assert_int_eq(selector_set_interest(f.env.selector, f.connector.fd, OP_NOOP),
                     SELECTOR_SUCCESS);
    drive(&f);
    ck_assert_int_eq(f.status, CONNECTOR_CONNECTED);
    ck_assert_int_eq(f.connector.peer.ss_family, AF_INET);
    ck_assert_uint_eq(f.timeouts, 1);
    ck_assert(f.connector.tally.any_refused);
    ck_assert_uint_eq(f.connector.tally.attempts, 3);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 3);
    ck_assert_uint_eq(metric(&f, "connect_fallbacks"), 1);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 1);
    ck_assert_uint_eq(f.closes, 2);

    connector_release(&f.connector);
    ck_assert_uint_eq(f.closes, 3);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 0);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

/* FR-007, FR-013, FR-016, NFR-017 */
START_TEST(denial_and_refusal_release_without_leaking) {
    struct fixture f;
    init(&f, false);
    struct sockaddr_in refused;
    refused_address(&refused);
    connector_init_address(&f.connector, &f.env, (const struct sockaddr *)&refused,
                           sizeof(refused));
    ck_assert_int_eq(connector_start(&f.connector), CONNECTOR_FAILED);
    ck_assert_uint_eq(f.connector.tally.attempts, 0);
    ck_assert_int_eq(connector_failure_reply(&f.connector.tally), SOCKS5_REPLY_NOT_ALLOWED);
    connector_release(&f.connector);

    ck_assert_int_eq(settings_set(f.settings, SETTING_ALLOW_LOOPBACK, "on", 2), SETTINGS_OK);
    connector_init_address(&f.connector, &f.env, (const struct sockaddr *)&refused,
                           sizeof(refused));
    f.status = connector_start(&f.connector);
    drive(&f);
    ck_assert_int_eq(f.status, CONNECTOR_FAILED);
    ck_assert_uint_eq(f.connector.tally.attempts, 1);
    ck_assert_int_eq(connector_failure_reply(&f.connector.tally), SOCKS5_REPLY_CONNECTION_REFUSED);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 0);
    finish(&f);
}
END_TEST

/* FR-006, FR-007, FR-021, NFR-017 */
START_TEST(unsupported_family_and_cancellation_preserve_descriptor_ownership) {
    struct fixture f;
    init(&f, true);
    struct sockaddr_in addr;
    int listener = local_socket(&addr, true);
    struct addrinfo *list = candidate("127.0.0.1", ntohs(addr.sin_port));
    list->ai_addr->sa_family = AF_UNSPEC;
    list->ai_next = candidate("127.0.0.1", ntohs(addr.sin_port));
    connector_init_list(&f.connector, &f.env, list);
    f.status = connector_start(&f.connector);
    ck_assert_int_ne(f.status, CONNECTOR_FAILED);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 1);

    if (f.status == CONNECTOR_PENDING) {
        ck_assert_int_eq(connector_take_fd(&f.connector), -1);
    }
    connector_release(&f.connector);
    connector_release(&f.connector);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 0);
    ck_assert_uint_eq(f.closes, 1);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 1);
    ck_assert_uint_eq(metric(&f, "connect_fallbacks"), 0);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

/* FR-006, FR-007 */
START_TEST(ipv6_candidate_can_fall_back_to_ipv4) {
    struct fixture f;
    init(&f, true);
    struct sockaddr_in addr;
    int listener = local_socket(&addr, true);
    struct addrinfo *first = candidate("::1", ntohs(addr.sin_port));
    first->ai_next = candidate("127.0.0.1", ntohs(addr.sin_port));
    connector_init_list(&f.connector, &f.env, first);
    f.status = connector_start(&f.connector);
    drive(&f);
    ck_assert_int_eq(f.status, CONNECTOR_CONNECTED);
    ck_assert_int_eq(f.connector.peer.ss_family, AF_INET);
    ck_assert_uint_ge(f.connector.tally.attempts, 1);
    ck_assert_uint_le(f.connector.tally.attempts, 2);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), f.connector.tally.attempts);
    ck_assert_uint_eq(metric(&f, "connect_fallbacks"), f.connector.tally.attempts - 1);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

/* FR-013, NFR-017 */
START_TEST(connected_peer_on_a_listener_port_is_denied_when_policy_changes) {
    struct fixture f;
    init(&f, true);
    struct sockaddr_in addr;
    int listener = local_socket(&addr, true);
    f.listeners.n = 1;
    f.listeners.items[0].wildcard = true;
    f.listeners.items[0].len = sizeof(addr);
    memcpy(&f.listeners.items[0].addr, &addr, sizeof(addr));

    connector_init_address(&f.connector, &f.env, (const struct sockaddr *)&addr, sizeof(addr));
    f.status = connector_start(&f.connector);
    if (f.status == CONNECTOR_PENDING) {
        ck_assert_int_eq(settings_set(f.settings, SETTING_ALLOW_LOOPBACK, "off", 3), SETTINGS_OK);
        drive(&f);
        ck_assert_int_eq(f.status, CONNECTOR_FAILED);
        ck_assert_uint_eq(f.connector.tally.denied, 1);
        ck_assert_uint_eq(metric(&f, "connect_attempts"), 0);
        ck_assert_int_eq(connector_failure_reply(&f.connector.tally), SOCKS5_REPLY_NOT_ALLOWED);
        ck_assert_uint_eq(metric(&f, "fds_in_use"), 0);
    } else {
        ck_assert_int_eq(f.status, CONNECTOR_CONNECTED);
    }
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

/* FR-007, NFR-008 */
START_TEST(unsupported_candidate_does_not_replace_the_attempt_error) {
    struct fixture f;
    init(&f, true);
    struct sockaddr_in addr;
    int listener = local_socket(&addr, true);
    struct addrinfo *first = candidate("127.0.0.1", ntohs(addr.sin_port));
    first->ai_next = candidate("127.0.0.1", ntohs(addr.sin_port));
    first->ai_next->ai_addr->sa_family = AF_UNSPEC;
    connector_init_list(&f.connector, &f.env, first);
    f.status = connector_start(&f.connector);
    ck_assert_int_eq(f.status, CONNECTOR_PENDING);
    ck_assert_int_eq(selector_set_interest(f.env.selector, f.connector.fd, OP_NOOP),
                     SELECTOR_SUCCESS);
    drive(&f);
    ck_assert_int_eq(f.status, CONNECTOR_FAILED);
    ck_assert_int_eq(connector_failure_reply(&f.connector.tally), SOCKS5_REPLY_TTL_EXPIRED);
    ck_assert_uint_eq(f.timeouts, 1);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 1);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

/* FR-006, NFR-017 */
START_TEST(registration_failure_releases_the_socket_and_tries_the_next_address) {
    struct fixture f;
    init(&f, true);
    fd_handler incomplete = handler;
    incomplete.handle_write = NULL;
    f.env.handler = &incomplete;
    struct sockaddr_in addr;
    int listener = local_socket(&addr, true);
    struct addrinfo *first = candidate("127.0.0.1", ntohs(addr.sin_port));
    first->ai_next = candidate("127.0.0.1", ntohs(addr.sin_port));
    connector_init_list(&f.connector, &f.env, first);
    ck_assert_int_eq(connector_start(&f.connector), CONNECTOR_FAILED);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 2);
    ck_assert_uint_eq(metric(&f, "connect_fallbacks"), 1);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 0);
    ck_assert_uint_eq(f.closes, 0);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

/* NFR-017 */
START_TEST(releasing_an_unused_connector_leaves_unowned_descriptors_open) {
    struct connector connector = {0};
    int before = fcntl(STDIN_FILENO, F_GETFD);
    connector_release(&connector);
    connector_release(&connector);
    ck_assert_int_eq(connector_take_fd(&connector), -1);
    ck_assert_int_eq(fcntl(STDIN_FILENO, F_GETFD), before);
}
END_TEST

/* C-005, FR-007, NFR-017 */
START_TEST(socket_creation_failure_does_not_count_as_an_attempt) {
    struct fixture f;
    init(&f, true);
    struct sockaddr_in addr;
    int listener = local_socket(&addr, true);
    connector_init_address(&f.connector, &f.env, (const struct sockaddr *)&addr, sizeof(addr));
    struct rlimit original;
    ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &original), 0);
    struct rlimit lowered = original;
    lowered.rlim_cur = 0;
    ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &lowered), 0);
    enum connector_status status = connector_start(&f.connector);
    int restored = setrlimit(RLIMIT_NOFILE, &original);
    ck_assert_int_eq(restored, 0);
    ck_assert_int_eq(status, CONNECTOR_FAILED);
    ck_assert_int_eq(f.connector.tally.last_error, EMFILE);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 0);
    ck_assert_uint_eq(metric(&f, "fds_in_use"), 0);
    ck_assert_int_eq(connector_failure_reply(&f.connector.tally), SOCKS5_REPLY_GENERAL_FAILURE);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

static unsigned transient_connect_calls;

static int retry_connect(int fd, const struct sockaddr *addr, socklen_t len) {
    if (++transient_connect_calls <= 2) {
        errno = transient_connect_calls == 1 ? EAGAIN : EWOULDBLOCK;
        return -1;
    }
    return connect(fd, addr, len);
}

/* NFR-007, C-005, spec 0003 criterion 46. */
START_TEST(transient_connect_retries_the_same_candidate) {
    struct fixture f;
    init(&f, true);
    f.env.connect_socket = retry_connect;
    transient_connect_calls = 0;
    struct sockaddr_in addr;
    const int listener = local_socket(&addr, true);
    connector_init_address(&f.connector, &f.env, (const struct sockaddr *)&addr, sizeof(addr));
    f.status = connector_start(&f.connector);
    ck_assert_int_eq(f.status, CONNECTOR_PENDING);
    ck_assert_uint_eq(transient_connect_calls, 1);
    ck_assert_int_eq(connector_on_writable(&f.connector), CONNECTOR_PENDING);
    ck_assert_uint_eq(transient_connect_calls, 1);
    drive(&f);
    ck_assert_int_eq(f.status, CONNECTOR_CONNECTED);
    ck_assert_uint_eq(transient_connect_calls, 3);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 1);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

static int unavailable_connect(int fd, const struct sockaddr *addr, socklen_t len) {
    (void)fd;
    (void)addr;
    (void)len;
    ++transient_connect_calls;
    errno = EAGAIN;
    return -1;
}

/* NFR-008, spec 0003 criterion 46: retries share one deadline. */
START_TEST(transient_connect_stops_at_the_original_deadline) {
    struct fixture f;
    init(&f, true);
    f.env.connect_socket = unavailable_connect;
    transient_connect_calls = 0;
    struct sockaddr_in addr;
    const int listener = local_socket(&addr, true);
    connector_init_address(&f.connector, &f.env, (const struct sockaddr *)&addr, sizeof(addr));
    f.status = connector_start(&f.connector);
    ck_assert_int_eq(f.status, CONNECTOR_PENDING);
    for (unsigned i = 0; f.status == CONNECTOR_PENDING && i < 150; ++i) {
        ck_assert_int_eq(selector_select(f.env.selector), SELECTOR_SUCCESS);
    }
    ck_assert_int_eq(f.status, CONNECTOR_FAILED);
    ck_assert_uint_gt(transient_connect_calls, 1);
    ck_assert_int_eq(connector_attempt_reply(&f.connector), SOCKS5_REPLY_TTL_EXPIRED);
    ck_assert_uint_eq(metric(&f, "connect_attempts"), 1);
    ck_assert_int_eq(close(listener), 0);
    finish(&f);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("connector");
    TCase *cases = tcase_create("network");
    tcase_add_test(cases, transient_connect_retries_the_same_candidate);
    tcase_add_test(cases, transient_connect_stops_at_the_original_deadline);
    tcase_add_test(cases, reply_codes_and_final_failure_priority);
    tcase_add_test(cases, filtered_timeout_refused_and_open_candidates_are_sequential);
    tcase_add_test(cases, denial_and_refusal_release_without_leaking);
    tcase_add_test(cases, unsupported_family_and_cancellation_preserve_descriptor_ownership);
    tcase_add_test(cases, connected_peer_on_a_listener_port_is_denied_when_policy_changes);
    tcase_add_test(cases, unsupported_candidate_does_not_replace_the_attempt_error);
    tcase_add_test(cases, registration_failure_releases_the_socket_and_tries_the_next_address);
    tcase_add_test(cases, releasing_an_unused_connector_leaves_unowned_descriptors_open);
    tcase_add_test(cases, socket_creation_failure_does_not_count_as_an_attempt);
    suite_add_tcase(suite, cases);
    TCase *single_address = tcase_create("single-address");
    tcase_add_test(single_address, single_address_hands_off_a_registered_nonblocking_socket);
    suite_add_tcase(suite, single_address);
    TCase *fallback = tcase_create("fallback-family");
    tcase_add_test(fallback, ipv6_candidate_can_fall_back_to_ipv4);
    suite_add_tcase(suite, fallback);
    return suite;
}
