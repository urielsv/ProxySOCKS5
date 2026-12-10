#include "server/socks5/session.h"

#include <check.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "core/resolver.h"
#include "server/access/access.h"
#include "server/access/accesslog.h"
#include "server/access/metrics.h"
#include "server/access/settings.h"
#include "server/access/users.h"
#include "support/test_main.h"

struct fixture {
    struct access access;
    fd_selector selector;
    struct socks5_server *server;
    struct resolver *resolver;
    int peer, client;
    size_t initial_registrations;
};

static pthread_mutex_t lookup_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t lookup_cv = PTHREAD_COND_INITIALIZER;
static bool lookup_hold;
static bool lookup_entered;
static bool lookup_finished;
static bool lookup_called;
static int lookup_result;
static char lookup_host[256];

static int test_lookup(const char *host, const char *port, const struct addrinfo *hints,
                       struct addrinfo **res) {
    pthread_mutex_lock(&lookup_mu);
    lookup_called = true;
    snprintf(lookup_host, sizeof lookup_host, "%s", host);
    if (lookup_hold) {
        lookup_entered = true;
        pthread_cond_broadcast(&lookup_cv);
        while (lookup_hold) {
            pthread_cond_wait(&lookup_cv, &lookup_mu);
        }
    }
    int result = lookup_result;
    pthread_mutex_unlock(&lookup_mu);
    int error = result == 0 ? getaddrinfo("127.0.0.1", port, hints, res) : result;
    pthread_mutex_lock(&lookup_mu);
    lookup_finished = true;
    pthread_cond_broadcast(&lookup_cv);
    pthread_mutex_unlock(&lookup_mu);
    return error;
}

static void release_lookup(void) {
    pthread_mutex_lock(&lookup_mu);
    lookup_hold = false;
    pthread_cond_broadcast(&lookup_cv);
    pthread_mutex_unlock(&lookup_mu);
}

static void reset_lookup(bool hold, int result) {
    pthread_mutex_lock(&lookup_mu);
    lookup_hold = hold;
    lookup_entered = false;
    lookup_finished = false;
    lookup_called = false;
    lookup_result = result;
    lookup_host[0] = '\0';
    pthread_mutex_unlock(&lookup_mu);
}

static void wait_lookup_finished(void) {
    struct timespec deadline;
    ck_assert_int_eq(clock_gettime(CLOCK_REALTIME, &deadline), 0);
    deadline.tv_sec += 2;
    pthread_mutex_lock(&lookup_mu);
    while (!lookup_finished) {
        ck_assert_int_eq(pthread_cond_timedwait(&lookup_cv, &lookup_mu, &deadline), 0);
    }
    pthread_mutex_unlock(&lookup_mu);
}

static void spare_block(struct selector_key *key) {
    (void)key;
}

static bool lookup_is_entered(void) {
    pthread_mutex_lock(&lookup_mu);
    bool entered = lookup_entered;
    pthread_mutex_unlock(&lookup_mu);
    return entered;
}

static void tick(struct fixture *f);

/* A tight select returns before the worker runs. Yield until the lookup is in the stub. */
static void drive_until_lookup(struct fixture *f) {
    for (int i = 0; i < 50 && !lookup_is_entered(); i++) {
        struct pollfd ready = {.fd = f->peer, .events = POLLIN};
        (void)poll(&ready, 1, 20);
        tick(f);
    }
    ck_assert(lookup_is_entered());
}

static void wait_lookup(void) {
    struct timespec deadline;
    ck_assert_int_eq(clock_gettime(CLOCK_REALTIME, &deadline), 0);
    deadline.tv_sec += 2;
    pthread_mutex_lock(&lookup_mu);
    while (!lookup_entered) {
        ck_assert_int_eq(pthread_cond_timedwait(&lookup_cv, &lookup_mu, &deadline), 0);
    }
    pthread_mutex_unlock(&lookup_mu);
}

static void open_session(struct fixture *f) {
    struct socks5_server_deps deps = {
        .selector = f->selector, .resolver = f->resolver, .access = &f->access};
    f->server = socks5_server_new(&deps);
    ck_assert_ptr_nonnull(f->server);
    int fds[2];
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[0]), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[1]), 0);
    f->client = fds[0];
    f->peer = fds[1];
    struct sockaddr_in client = {.sin_family = AF_INET};
    ck_assert_ptr_nonnull(socks5_session_new(f->server, &deps, fds[0],
                                             (const struct sockaddr *)&client, sizeof(client)));
    ck_assert_uint_eq(socks5_server_sessions(f->server), 1);
}

static void setup(struct fixture *f, bool short_deadlines) {
    const struct timespec start = {0};
    const struct access_limits limits = {4, 4};
    ck_assert_int_eq(access_init(&f->access, &limits, &start), 0);
    ck_assert_int_eq(users_add(f->access.users, (const uint8_t *)"u", 1, (const uint8_t *)"p", 1,
                               USER_ROLE_USER),
                     USERS_OK);
    ck_assert_int_eq(settings_set(f->access.settings, SETTING_ALLOW_LOOPBACK, "on", 2),
                     SETTINGS_OK);
    if (short_deadlines) {
        ck_assert_int_eq(settings_set(f->access.settings, SETTING_HANDSHAKE_TIMEOUT, "1", 1),
                         SETTINGS_OK);
        ck_assert_int_eq(settings_set(f->access.settings, SETTING_IDLE_TIMEOUT, "1", 1),
                         SETTINGS_OK);
    }
    f->resolver = NULL;
    f->selector = selector_new(8);
    ck_assert_ptr_nonnull(f->selector);
    f->initial_registrations = selector_count(f->selector);
    open_session(f);
}

static uint64_t metric_of(struct fixture *f, const char *name) {
    struct metric_value snapshot[METRICS_COUNT];
    const struct timespec now = {0};
    ck_assert_uint_eq(metrics_snapshot(f->access.metrics, &now, snapshot), METRICS_COUNT);
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        if (strcmp(snapshot[i].name, name) == 0) {
            return snapshot[i].value;
        }
    }
    ck_abort_msg("missing %s", name);
    return 0;
}

static const char *last_record(struct fixture *f) {
    uint64_t end = accesslog_end(f->access.log);
    const char *line = NULL;
    size_t len = 0;
    ck_assert_uint_gt(end, 0);
    ck_assert(accesslog_get(f->access.log, end - 1, &line, &len));
    return line;
}

static void cleanup(struct fixture *f) {
    release_lookup();
    if (f->resolver != NULL) {
        for (int i = 0; i < 4; i++) {
            selector_wake(f->selector);
            ck_assert_int_eq(selector_select(f->selector), SELECTOR_SUCCESS);
        }
        resolver_destroy(f->resolver);
        f->resolver = NULL;
    }
    socks5_server_close(f->server);
    ck_assert_uint_eq(socks5_server_sessions(f->server), 0);
    ck_assert_uint_eq(selector_count(f->selector), f->initial_registrations);
    ck_assert_uint_eq(metric_of(f, "sessions_current"), 0);
    ck_assert_uint_eq(metric_of(f, "fds_in_use"), 0);
    socks5_server_free(f->server);
    selector_destroy(f->selector);
    if (f->peer >= 0) {
        ck_assert_int_eq(close(f->peer), 0);
    }
    access_destroy(&f->access);
}

static void tick(struct fixture *f) {
    selector_wake(f->selector);
    ck_assert_int_eq(selector_select(f->selector), SELECTOR_SUCCESS);
}

/* The peer and the target are non-blocking, so one read can be short or early. */
static ssize_t read_ready(struct fixture *f, int fd, void *buf, size_t len) {
    uint8_t *out = buf;
    size_t got = 0;
    for (int i = 0; i < 40 && got < len; i++) {
        ssize_t n = read(fd, out + got, len - got);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n == 0) {
            return got == 0 ? 0 : (ssize_t)got;
        }
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
        tick(f);
    }
    return (ssize_t)got;
}

static int accept_ready(struct fixture *f, int listener) {
    for (int i = 0; i < 40; i++) {
        int fd = accept(listener, NULL, NULL);
        if (fd >= 0) {
            return fd;
        }
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        tick(f);
        /* A forced selector wake does not give the TCP handshake time to finish. */
        struct pollfd ready = {.fd = listener, .events = POLLIN};
        const int status = poll(&ready, 1, 20);
        ck_assert(status >= 0 || errno == EINTR);
    }
    return -1;
}

/* FR-009, FR-010, FR-011, FR-015, NFR-017 */
START_TEST(pipelined_handshake_and_linger) {
    struct fixture f;
    setup(&f, false);
    const uint8_t handshake[] = {5, 1, 2, 1, 1, 'u', 1, 'p', 5, 2, 0, 1, 127, 0, 0, 1, 0, 1};
    const uint8_t expected[] = {5, 2, 1, 0, 5, 7, 0, 1, 0, 0, 0, 0, 0, 0};
    ck_assert_int_eq(write(f.peer, handshake, sizeof(handshake)), sizeof(handshake));
    for (size_t i = 0; i < 4; ++i) {
        tick(&f);
    }
    uint8_t reply[sizeof(expected)];
    ck_assert_int_eq(read_ready(&f, f.peer, reply, sizeof(reply)), (ssize_t)sizeof(reply));
    ck_assert_mem_eq(reply, expected, sizeof(reply));
    ck_assert_int_eq(read(f.peer, reply, sizeof(reply)), 0);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 1);
    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    tick(&f);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    cleanup(&f);
}
END_TEST

static int target_listener(struct sockaddr_in *address) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    ck_assert_int_ge(fd, 0);
    *address = (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(0x7f000001)};
    ck_assert_int_eq(bind(fd, (const struct sockaddr *)address, sizeof(*address)), 0);
    ck_assert_int_eq(listen(fd, 1), 0);
    ck_assert_int_eq(selector_fd_set_nio(fd), 0);
    socklen_t len = sizeof(*address);
    ck_assert_int_eq(getsockname(fd, (struct sockaddr *)address, &len), 0);
    return fd;
}

static void send_connect(int peer, const struct sockaddr_in *address) {
    uint8_t handshake[] = {
        5, 1, 2, 1, 1, 'u', 1, 'p', 5, 1, 0, 1, 127, 0, 0, 1, 0, 0, 'e', 'a', 'r', 'l', 'y',
    };
    memcpy(handshake + 16, &address->sin_port, sizeof(address->sin_port));
    ck_assert_int_eq(write(peer, handshake, sizeof(handshake)), sizeof(handshake));
}

static void drive(struct fixture *f, unsigned ticks) {
    for (unsigned i = 0; i < ticks; ++i) {
        tick(f);
    }
}

/* FR-003, FR-014, NFR-007, NFR-008 */
START_TEST(early_data_and_idle_timeout) {
    struct fixture f;
    setup(&f, false);
    ck_assert_int_eq(settings_set(f.access.settings, SETTING_IDLE_TIMEOUT, "1", 1), SETTINGS_OK);
    struct sockaddr_in address;
    int listener = target_listener(&address);
    send_connect(f.peer, &address);
    int dest = accept_ready(&f, listener);
    ck_assert_int_ge(dest, 0);
    ck_assert_int_eq(selector_fd_set_nio(dest), 0);

    uint8_t data[14];
    ck_assert_int_eq(read_ready(&f, f.peer, data, sizeof(data)), (ssize_t)sizeof(data));
    const uint8_t prefix[] = {5, 2, 1, 0, 5, 0, 0, 1};
    ck_assert_mem_eq(data, prefix, sizeof(prefix));
    ck_assert_int_eq(read_ready(&f, dest, data, 5), 5);
    ck_assert_mem_eq(data, "early", 5);
    ck_assert_int_eq(write(dest, "pong", 4), 4);
    drive(&f, 3);
    ck_assert_int_eq(read_ready(&f, f.peer, data, 4), 4);
    ck_assert_mem_eq(data, "pong", 4);

    /* The first deadline may re-arm when it predates the last transfer. */
    for (unsigned i = 0; i < 3 && socks5_server_sessions(f.server) != 0; ++i) {
        ck_assert_int_eq(selector_select(f.selector), SELECTOR_SUCCESS);
    }
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    ck_assert_int_eq(read(f.peer, data, sizeof(data)), 0);
    ck_assert_int_eq(close(dest), 0);
    ck_assert_int_eq(close(listener), 0);
    cleanup(&f);
}
END_TEST

/* FR-012, NFR-017 */
START_TEST(close_while_connecting) {
    struct fixture f;
    setup(&f, false);
    struct sockaddr_in address;
    int listener = target_listener(&address);
    send_connect(f.peer, &address);
    drive(&f, 3);
    ck_assert_uint_eq(selector_count(f.selector), f.initial_registrations + 2);
    cleanup(&f);
    ck_assert_int_eq(close(listener), 0);
}
END_TEST

/* C-005, FR-015, NFR-007 */
START_TEST(linger_partial_write) {
    struct fixture f;
    setup(&f, false);
    uint8_t filler[4096] = {0};
    size_t queued = 0;
    for (unsigned i = 0; i < 128; ++i) {
        ssize_t n = send(f.client, filler, sizeof(filler), 0);
        if (n < 0) {
            ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
            break;
        }
        queued += (size_t)n;
    }
    ck_assert_uint_gt(queued, 0);
    ck_assert_uint_lt(queued, 128 * sizeof(filler));

    const uint8_t hello[] = {5, 1, 0};
    ck_assert_int_eq(write(f.peer, hello, sizeof(hello)), sizeof(hello));
    drive(&f, 3);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 1);
    while (queued > 0) {
        size_t size = queued < sizeof(filler) ? queued : sizeof(filler);
        ssize_t n = read(f.peer, filler, size);
        ck_assert_int_gt(n, 0);
        queued -= (size_t)n;
    }
    drive(&f, 2);
    ck_assert_int_eq(read(f.peer, filler, sizeof(filler)), 2);
    const uint8_t expected[] = {5, 0xff};
    ck_assert_mem_eq(filler, expected, sizeof(expected));
    ck_assert_int_eq(read(f.peer, filler, sizeof(filler)), 0);
    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    tick(&f);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    cleanup(&f);
}
END_TEST

static void wait_ms(long ms) {
    struct timespec remaining = {.tv_nsec = ms * 1000000};
    while (nanosleep(&remaining, &remaining) < 0) {
        ck_assert_int_eq(errno, EINTR);
    }
}

/* NFR-008, ADR-0021 */
START_TEST(reply_after_long_connect) {
    struct fixture f;
    setup(&f, true);
    struct sockaddr_in address;
    int listener = target_listener(&address);

    wait_ms(600);
    send_connect(f.peer, &address);
    drive(&f, 4);
    wait_ms(550);
    drive(&f, 4);
    uint8_t data[14];
    ck_assert_int_eq(read_ready(&f, f.peer, data, sizeof(data)), (ssize_t)sizeof(data));
    ck_assert_int_eq(data[5], 0);
    cleanup(&f);
    ck_assert_int_eq(close(listener), 0);
}
END_TEST

/* C-005, NFR-007 */
START_TEST(spurious_wakeup) {
    struct fixture f;
    setup(&f, false);
    drive(&f, 3);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 1);
    uint8_t data;
    ck_assert_int_eq(read(f.peer, &data, sizeof(data)), -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    tick(&f);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    cleanup(&f);
}
END_TEST

/* FR-004, FR-015 */
START_TEST(connect_ipv6_destination) {
    int listener = socket(AF_INET6, SOCK_STREAM, 0);
    if (listener < 0 && errno == EAFNOSUPPORT) {
        return;
    }
    ck_assert_int_ge(listener, 0);
    struct sockaddr_in6 address = {.sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT};
    if (bind(listener, (const struct sockaddr *)&address, sizeof(address)) < 0) {
        ck_assert_int_eq(errno, EADDRNOTAVAIL);
        ck_assert_int_eq(close(listener), 0);
        return;
    }
    ck_assert_int_eq(listen(listener, 1), 0);
    socklen_t len = sizeof(address);
    ck_assert_int_eq(getsockname(listener, (struct sockaddr *)&address, &len), 0);

    struct fixture f;
    setup(&f, false);
    uint8_t handshake[31] = {5, 1, 2, 1, 1, 'u', 1, 'p', 5, 1, 0, 4};
    memcpy(handshake + 12, &address.sin6_addr, 16);
    memcpy(handshake + 28, &address.sin6_port, sizeof(address.sin6_port));
    handshake[30] = 'x';
    ck_assert_int_eq(write(f.peer, handshake, sizeof(handshake)), sizeof(handshake));
    drive(&f, 8);

    uint8_t reply[26];
    ck_assert_int_eq(read_ready(&f, f.peer, reply, sizeof(reply)), (ssize_t)sizeof(reply));
    const uint8_t expected[] = {5, 2, 1, 0, 5, 0, 0, 4};
    ck_assert_mem_eq(reply, expected, sizeof(expected));
    cleanup(&f);
    ck_assert_int_eq(close(listener), 0);
}
END_TEST

static void setup_with_resolver(struct fixture *f, unsigned workers, unsigned queue) {
    setup(f, false);
    socks5_server_close(f->server);
    ck_assert_int_eq(close(f->peer), 0);
    socks5_server_free(f->server);
    struct resolver_config config = {
        .workers = workers, .queue_capacity = queue, .lookup = test_lookup};
    f->resolver = resolver_new(f->selector, &config);
    ck_assert_ptr_nonnull(f->resolver);
    f->initial_registrations = selector_count(f->selector);
    open_session(f);
}

static void send_domain(int peer, const char *name, uint16_t port, const char *extra) {
    uint8_t buf[160];
    uint8_t head[] = {5, 1, 2, 1, 1, 'u', 1, 'p', 5, 1, 0, 3};
    size_t name_len = strlen(name);
    size_t extra_len = extra == NULL ? 0 : strlen(extra);
    ck_assert_uint_lt(name_len, 256);
    memcpy(buf, head, sizeof head);
    buf[sizeof head] = (uint8_t)name_len;
    memcpy(buf + sizeof head + 1, name, name_len);
    uint16_t net_port = htons(port);
    memcpy(buf + sizeof head + 1 + name_len, &net_port, sizeof net_port);
    size_t n = sizeof head + 1 + name_len + sizeof net_port;
    if (extra_len != 0) {
        memcpy(buf + n, extra, extra_len);
        n += extra_len;
    }
    ck_assert_int_eq(write(peer, buf, n), (ssize_t)n);
}

static void read_status(struct fixture *f, uint8_t expected) {
    uint8_t reply[14];
    ck_assert_int_eq(read_ready(f, f->peer, reply, sizeof reply), (ssize_t)sizeof reply);
    const uint8_t prefix[] = {5, 2, 1, 0, 5, expected};
    ck_assert_mem_eq(reply, prefix, sizeof prefix);
}

/* FR-005, FR-006, FR-021, FR-041 */
START_TEST(a_domain_is_resolved_and_recorded) {
    struct fixture f;
    reset_lookup(false, 0);
    setup_with_resolver(&f, 1, 4);
    struct sockaddr_in address;
    int listener = target_listener(&address);
    uint16_t port = ntohs(address.sin_port);
    send_domain(f.peer, "example.com.", port, "early");
    drive(&f, 8);
    wait_lookup_finished();
    /* The result is posted after the lookup returns. Yield so that wake is taken. */
    for (int i = 0; i < 25; i++) {
        struct pollfd ready = {.fd = f.peer, .events = POLLIN};
        (void)poll(&ready, 1, 20);
        tick(&f);
    }
    read_status(&f, 0);
    char seen[sizeof lookup_host];
    pthread_mutex_lock(&lookup_mu);
    snprintf(seen, sizeof seen, "%s", lookup_host);
    pthread_mutex_unlock(&lookup_mu);
    ck_assert_str_eq(seen, "example.com.");

    int dest = accept_ready(&f, listener);
    ck_assert_int_ge(dest, 0);
    uint8_t early[5];
    ck_assert_int_eq(read_ready(&f, dest, early, sizeof early), (ssize_t)sizeof early);
    ck_assert_mem_eq(early, "early", 5);
    ck_assert_uint_eq(metric_of(&f, "resolve_total"), 1);
    ck_assert_uint_eq(metric_of(&f, "resolve_failures"), 0);
    ck_assert_uint_eq(metric_of(&f, "bytes_client_to_destination"), 5);
    ck_assert_uint_eq(metric_of(&f, "auth_success"), 1);

    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    ck_assert_int_eq(close(dest), 0);
    for (int i = 0; i < 16 && socks5_server_sessions(f.server) != 0; i++) {
        tick(&f);
    }
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    const char *record = last_record(&f);
    ck_assert_ptr_nonnull(strstr(record, " example.com.:"));
    ck_assert_ptr_nonnull(strstr(record, " 0x00 "));
    ck_assert_ptr_nonnull(strstr(record, " 5 "));
    ck_assert_int_eq(close(listener), 0);
    cleanup(&f);
}
END_TEST

/* FR-016 */
START_TEST(an_ip_literal_in_a_domain_skips_the_resolver) {
    struct fixture f;
    reset_lookup(false, EAI_NONAME);
    setup_with_resolver(&f, 1, 4);
    struct sockaddr_in address;
    int listener = target_listener(&address);
    send_domain(f.peer, "127.0.0.1", ntohs(address.sin_port), NULL);
    read_status(&f, 0);
    pthread_mutex_lock(&lookup_mu);
    bool called = lookup_called;
    pthread_mutex_unlock(&lookup_mu);
    ck_assert(!called);
    int dest = accept_ready(&f, listener);
    ck_assert_int_ge(dest, 0);
    ck_assert_int_eq(close(dest), 0);
    ck_assert_int_eq(close(listener), 0);
    cleanup(&f);
}
END_TEST

/* NFR-012 */
START_TEST(a_full_resolver_queue_is_a_general_failure) {
    struct fixture f;
    reset_lookup(true, EAI_NONAME);
    setup_with_resolver(&f, 1, 1);
    int spare[2];
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, spare), 0);
    selector_id id;
    static const fd_handler holder = {.handle_block = spare_block};
    ck_assert_int_eq(selector_register(f.selector, spare[0], &holder, OP_NOOP, NULL, &id),
                     SELECTOR_SUCCESS);
    resolver_job_id first, second;
    ck_assert_int_eq(resolver_submit(f.resolver, "held.example", 80, id, &first), RESOLVER_OK);
    wait_lookup();
    ck_assert_int_eq(resolver_submit(f.resolver, "queued.example", 80, id, &second), RESOLVER_OK);
    send_domain(f.peer, "example.com", 80, NULL);
    read_status(&f, 1);
    ck_assert_uint_eq(metric_of(&f, "resolve_total"), 0);
    release_lookup();
    for (int i = 0; i < 8; i++) {
        tick(&f);
    }
    ck_assert_int_eq(selector_unregister_fd(f.selector, spare[0]), SELECTOR_SUCCESS);
    ck_assert_int_eq(close(spare[0]), 0);
    ck_assert_int_eq(close(spare[1]), 0);
    cleanup(&f);
}
END_TEST

/* FR-007, NFR-008, ADR-0004 */
START_TEST(resolve_timeout_cancels_and_answers_host_unreachable) {
    struct fixture f;
    reset_lookup(true, EAI_NONAME);
    setup_with_resolver(&f, 1, 4);
    ck_assert_int_eq(settings_set(f.access.settings, SETTING_RESOLVE_TIMEOUT, "1", 1), SETTINGS_OK);
    send_domain(f.peer, "slow.example", 80, NULL);
    drive_until_lookup(&f);
    ck_assert_int_eq(selector_select(f.selector), SELECTOR_SUCCESS);
    read_status(&f, 4);
    ck_assert_uint_eq(metric_of(&f, "resolve_failures"), 1);
    cleanup(&f);
}
END_TEST

/* NFR-017, ADR-0004 */
START_TEST(close_while_resolving_cancels_the_job) {
    struct fixture f;
    reset_lookup(true, EAI_NONAME);
    setup_with_resolver(&f, 1, 4);
    send_domain(f.peer, "slow.example", 80, NULL);
    drive_until_lookup(&f);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 1);
    socks5_server_close(f.server);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    const char *record = last_record(&f);
    ck_assert_ptr_nonnull(strstr(record, " slow.example:80 "));
    ck_assert_ptr_nonnull(strstr(record, " - "));
    cleanup(&f);
}
END_TEST

/* FR-010, FR-042, FR-021 */
START_TEST(rejected_credentials_are_recorded_without_the_password) {
    struct fixture f;
    setup(&f, false);
    const uint8_t handshake[] = {5, 1, 2, 1, 1, 'u', 6, 's', 'e', 'c', 'r', 'e', 't'};
    ck_assert_int_eq(write(f.peer, handshake, sizeof handshake), (ssize_t)sizeof handshake);
    uint8_t reply[4];
    ck_assert_int_eq(read_ready(&f, f.peer, reply, sizeof reply), (ssize_t)sizeof reply);
    const uint8_t expected[] = {5, 2, 1, 1};
    ck_assert_mem_eq(reply, expected, sizeof expected);
    ck_assert_uint_eq(metric_of(&f, "auth_failure"), 1);
    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    for (int i = 0; i < 8 && socks5_server_sessions(f.server) != 0; i++) {
        tick(&f);
    }
    const char *record = last_record(&f);
    ck_assert_ptr_nonnull(strstr(record, "auth-fail"));
    ck_assert_ptr_nonnull(strstr(record, " u "));
    ck_assert_ptr_eq(strstr(record, "secret"), NULL);
    cleanup(&f);
}
END_TEST

/* FR-032, FR-040, FR-021 */
START_TEST(revoking_the_user_closes_the_session_and_keeps_the_record) {
    struct fixture f;
    setup(&f, false);
    struct sockaddr_in address;
    int listener = target_listener(&address);
    send_connect(f.peer, &address);
    drive(&f, 8);
    int dest = accept_ready(&f, listener);
    ck_assert_int_ge(dest, 0);
    ck_assert_int_eq(selector_fd_set_nio(dest), 0);
    uint8_t early[5];
    ck_assert_int_eq(read_ready(&f, dest, early, sizeof early), (ssize_t)sizeof early);
    ck_assert_mem_eq(early, "early", sizeof early);
    struct users_info info;
    ck_assert(users_next(f.access.users, NULL, 0, &info));
    ck_assert_uint_eq(info.open_sessions, 1);

    size_t revoked = 0;
    ck_assert_int_eq(users_delete(f.access.users, (const uint8_t *)"u", 1, (const uint8_t *)"other",
                                  5, false, &revoked),
                     USERS_OK);
    ck_assert_uint_eq(revoked, 1);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    const char *record = last_record(&f);
    ck_assert_ptr_nonnull(strstr(record, " 0x00 "));
    ck_assert_ptr_nonnull(strstr(record, " 5 "));
    ck_assert_int_eq(close(dest), 0);
    ck_assert_int_eq(close(listener), 0);
    cleanup(&f);
}
END_TEST

static void revoke_user(struct fixture *f) {
    size_t revoked = 0;
    ck_assert_int_eq(users_delete(f->access.users, (const uint8_t *)"u", 1,
                                  (const uint8_t *)"other", 5, false, &revoked),
                     USERS_OK);
    ck_assert_uint_eq(revoked, 1);
    ck_assert_uint_eq(socks5_server_sessions(f->server), 0);
}

/* FR-032, FR-040 */
START_TEST(revoke_each_state) {
    struct fixture reading;
    setup(&reading, false);
    const uint8_t auth[] = {5, 1, 2, 1, 1, 'u', 1, 'p'};
    ck_assert_int_eq(write(reading.peer, auth, sizeof auth), (ssize_t)sizeof auth);
    uint8_t method[4];
    ck_assert_int_eq(read_ready(&reading, reading.peer, method, sizeof method),
                     (ssize_t)sizeof method);
    revoke_user(&reading);
    ck_assert_ptr_nonnull(strstr(last_record(&reading), " u "));
    ck_assert_ptr_nonnull(strstr(last_record(&reading), " - "));
    cleanup(&reading);

    struct fixture resolving;
    reset_lookup(true, EAI_NONAME);
    setup_with_resolver(&resolving, 1, 4);
    send_domain(resolving.peer, "slow.example", 80, NULL);
    drive_until_lookup(&resolving);
    revoke_user(&resolving);
    ck_assert_ptr_nonnull(strstr(last_record(&resolving), " slow.example:80 "));
    ck_assert_ptr_nonnull(strstr(last_record(&resolving), " - "));
    cleanup(&resolving);

    struct fixture connecting;
    setup(&connecting, false);
    const uint8_t blackhole[] = {5, 1, 2, 1, 1, 'u', 1, 'p', 5, 1, 0, 1, 192, 0, 2, 1, 0, 80};
    ck_assert_int_eq(write(connecting.peer, blackhole, sizeof blackhole),
                     (ssize_t)sizeof blackhole);
    drive(&connecting, 8);
    ck_assert_uint_eq(socks5_server_sessions(connecting.server), 1);
    revoke_user(&connecting);
    ck_assert_ptr_nonnull(strstr(last_record(&connecting), " - "));
    cleanup(&connecting);
}
END_TEST

/* FR-015, NFR-017 */
START_TEST(reset_before_the_reply_still_records_the_request) {
    struct fixture f;
    reset_lookup(true, EAI_NONAME);
    setup_with_resolver(&f, 1, 4);
    send_domain(f.peer, "example.com", 80, NULL);
    drive_until_lookup(&f);
    ck_assert_int_eq(close(f.peer), 0);
    f.peer = -1;
    release_lookup();
    wait_lookup_finished();
    for (int i = 0; i < 40 && socks5_server_sessions(f.server) != 0; i++) {
        tick(&f);
    }
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    ck_assert_ptr_nonnull(strstr(last_record(&f), " example.com:80 "));
    cleanup(&f);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("SOCKS sessions");
    TCase *sessions = tcase_create("selector");
    tcase_add_test(sessions, pipelined_handshake_and_linger);
    tcase_add_test(sessions, early_data_and_idle_timeout);
    tcase_add_test(sessions, close_while_connecting);
    tcase_add_test(sessions, linger_partial_write);
    tcase_add_test(sessions, reply_after_long_connect);
    tcase_add_test(sessions, spurious_wakeup);
    tcase_add_test(sessions, connect_ipv6_destination);
    tcase_add_test(sessions, a_domain_is_resolved_and_recorded);
    tcase_add_test(sessions, an_ip_literal_in_a_domain_skips_the_resolver);
    tcase_add_test(sessions, a_full_resolver_queue_is_a_general_failure);
    tcase_add_test(sessions, resolve_timeout_cancels_and_answers_host_unreachable);
    tcase_add_test(sessions, close_while_resolving_cancels_the_job);
    tcase_add_test(sessions, rejected_credentials_are_recorded_without_the_password);
    tcase_add_test(sessions, revoking_the_user_closes_the_session_and_keeps_the_record);
    tcase_add_test(sessions, revoke_each_state);
    tcase_add_test(sessions, reset_before_the_reply_still_records_the_request);
    suite_add_tcase(suite, sessions);
    return suite;
}
