#include "core/resolver.h"

#include "common/log.h"
#include "support/test_main.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct received {
    struct resolver *resolver;
    resolver_job_id id;
    struct resolver_result result;
    unsigned calls;
};

static void take_result(struct selector_key *key) {
    struct received *received = key->data;
    received->calls++;
    ck_assert_int_eq(resolver_take(received->resolver, received->id, &received->result),
                     RESOLVER_OK);
    struct resolver_result second;
    ck_assert_int_eq(resolver_take(received->resolver, received->id, &second), RESOLVER_STALE);
}

/* FR-005, FR-021, NFR-012, NFR-017 */
START_TEST(resolver_delivers_an_owned_address_result_exactly_once) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct resolver_config config = {.workers = 1, .queue_capacity = 2};
    struct received received = {.resolver = resolver_new(s, &config)};
    ck_assert_ptr_nonnull(received.resolver);

    selector_id owner;
    const fd_handler handler = {.handle_block = take_result};
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &received, &owner),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_submit(received.resolver, "", 80, owner, &received.id),
                     RESOLVER_IARGS);
    ck_assert_int_eq(resolver_submit(received.resolver, "127.0.0.1", 80, owner, &received.id),
                     RESOLVER_OK);
    ck_assert_int_eq(resolver_take(received.resolver, received.id, &received.result),
                     RESOLVER_STALE);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(received.calls, 1);
    ck_assert_int_eq(received.result.gai_error, 0);
    ck_assert_ptr_nonnull(received.result.addrs);
    ck_assert_int_eq(received.result.addrs->ai_family, AF_INET);
    freeaddrinfo(received.result.addrs);
    resolver_destroy(received.resolver);
    selector_destroy(s);
}
END_TEST

static pthread_mutex_t gate_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_changed = PTHREAD_COND_INITIALIZER;
static unsigned gates_entered, gates_opened;

/* Lookups are stubbed (or use numeric hosts and localhost) so the tests stay hermetic: no DNS. */
static int controlled_lookup(const char *host, const char *port, const struct addrinfo *hints,
                             struct addrinfo **result) {
    sigset_t mask;
    if (pthread_sigmask(SIG_SETMASK, NULL, &mask) != 0 || sigismember(&mask, SIGUSR1) != 1 ||
        hints->ai_family != AF_UNSPEC || hints->ai_socktype != SOCK_STREAM ||
        !(hints->ai_flags & AI_NUMERICSERV)) {
        errno = EINVAL;
        return EAI_SYSTEM;
    }
    if (strcmp(host, "hold") == 0) {
        (void)pthread_mutex_lock(&gate_mutex);
        const unsigned gate = ++gates_entered;
        (void)pthread_cond_broadcast(&gate_changed);
        while (gates_opened < gate) {
            (void)pthread_cond_wait(&gate_changed, &gate_mutex);
        }
        (void)pthread_mutex_unlock(&gate_mutex);
    }
    if (strcmp(host, "missing.invalid") == 0) {
        return EAI_NONAME;
    }
    return getaddrinfo("127.0.0.1", port, hints, result);
}

static void wait_for_gate(unsigned gate) {
    ck_assert_int_eq(pthread_mutex_lock(&gate_mutex), 0);
    while (gates_entered < gate) {
        ck_assert_int_eq(pthread_cond_wait(&gate_changed, &gate_mutex), 0);
    }
    ck_assert_int_eq(pthread_mutex_unlock(&gate_mutex), 0);
}

static void open_gate(unsigned gate) {
    ck_assert_int_eq(pthread_mutex_lock(&gate_mutex), 0);
    gates_opened = gate;
    ck_assert_int_eq(pthread_cond_broadcast(&gate_changed), 0);
    ck_assert_int_eq(pthread_mutex_unlock(&gate_mutex), 0);
}

static void poll_until_received(fd_selector s, struct received *received) {
    for (unsigned tries = 0; tries < 8 && received->calls == 0; tries++) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    }
    ck_assert_uint_eq(received->calls, 1);
}

START_TEST(queued_running_and_done_jobs_can_be_cancelled_without_delivering_stale_results) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct resolver_config config = {
        .workers = 1, .queue_capacity = 2, .lookup = controlled_lookup};
    gates_entered = gates_opened = 0;
    struct received received = {.resolver = resolver_new(s, &config)};
    ck_assert_ptr_nonnull(received.resolver);
    struct resolver *r = received.resolver;

    const fd_handler handler = {.handle_block = take_result};
    selector_id owner, current;
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &received, &owner),
                     SELECTOR_SUCCESS);
    resolver_job_id running, queued, completed, orphan;
    ck_assert_int_eq(resolver_submit(r, "hold", 80, owner, &running), RESOLVER_OK);
    wait_for_gate(1);
    ck_assert_int_eq(resolver_submit(r, "ignored", 80, owner, &queued), RESOLVER_OK);
    ck_assert_int_eq(resolver_submit(r, "localhost", 80, owner, &completed), RESOLVER_OK);
    ck_assert_int_eq(resolver_submit(r, "hold", 80, owner, &orphan), RESOLVER_FULL);
    ck_assert_int_eq(resolver_cancel(r, queued), RESOLVER_OK);
    ck_assert_int_eq(resolver_cancel(r, queued), RESOLVER_STALE);
    ck_assert_int_eq(resolver_submit(r, "hold", 80, owner, &orphan), RESOLVER_OK);
    ck_assert_int_eq(resolver_cancel(r, running), RESOLVER_OK);
    open_gate(1);

    wait_for_gate(2);
    ck_assert_int_eq(resolver_cancel(r, completed), RESOLVER_OK);
    ck_assert_int_eq(selector_unregister_fd(s, 0), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &received, &current),
                     SELECTOR_SUCCESS);
    int logs[2];
    ck_assert_int_eq(pipe(logs), 0);
    log_init("resolver-test", logs[1]);
    open_gate(2);
    ck_assert_int_eq(resolver_submit(r, "missing.invalid", 80, current, &received.id),
                     RESOLVER_FULL);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(received.calls, 0);
    ck_assert_int_eq(resolver_submit(r, "missing.invalid", 80, current, &received.id), RESOLVER_OK);
    poll_until_received(s, &received);
    ck_assert_int_eq(received.result.gai_error, EAI_NONAME);
    ck_assert_ptr_null(received.result.addrs);
    ck_assert_int_eq(resolver_cancel(r, running), RESOLVER_STALE);
    ck_assert_int_eq(resolver_cancel(r, completed), RESOLVER_STALE);
    ck_assert_int_eq(close(logs[1]), 0);
    log_init("socks5", STDERR_FILENO);
    char warning[LOG_LINE_MAX + 1];
    const ssize_t length = read(logs[0], warning, sizeof warning - 1);
    ck_assert_int_gt(length, 0);
    warning[length] = '\0';
    ck_assert_ptr_nonnull(strstr(warning, "warn: resolver result belongs to stale descriptor"));
    ck_assert_int_eq(close(logs[0]), 0);

    resolver_destroy(r);
    selector_destroy(s);
}
END_TEST

/* NFR-017, criterion 55: a zeroed id, as in a session that never submitted, owns no job. */
START_TEST(zeroed_job_id_never_cancels_the_live_job_in_slot_zero) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct resolver_config config = {
        .workers = 1, .queue_capacity = 1, .lookup = controlled_lookup};
    gates_entered = gates_opened = 0;
    struct received received = {.resolver = resolver_new(s, &config)};
    ck_assert_ptr_nonnull(received.resolver);

    selector_id owner;
    const fd_handler handler = {.handle_block = take_result};
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &received, &owner),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_submit(received.resolver, "hold", 80, owner, &received.id),
                     RESOLVER_OK);
    ck_assert_uint_eq(received.id.slot, 0);
    wait_for_gate(1);
    const resolver_job_id zeroed = {0};
    ck_assert_int_eq(resolver_cancel(received.resolver, zeroed), RESOLVER_STALE);
    open_gate(1);
    poll_until_received(s, &received);
    ck_assert_int_eq(received.result.gai_error, 0);
    ck_assert_ptr_nonnull(received.result.addrs);
    freeaddrinfo(received.result.addrs);
    resolver_destroy(received.resolver);
    selector_destroy(s);
}
END_TEST

/* NFR-013, criterion 51: 255 bytes is the longest host a SOCKS5 domain name can carry. */
START_TEST(host_length_is_bounded_at_255_bytes) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct resolver_config config = {
        .workers = 1, .queue_capacity = 1, .lookup = controlled_lookup};
    gates_entered = gates_opened = 0;
    struct received received = {.resolver = resolver_new(s, &config)};
    ck_assert_ptr_nonnull(received.resolver);

    selector_id owner;
    const fd_handler handler = {.handle_block = take_result};
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &received, &owner),
                     SELECTOR_SUCCESS);
    char host[257];
    memset(host, 'a', sizeof host - 1);
    host[256] = '\0';
    resolver_job_id rejected;
    ck_assert_int_eq(resolver_submit(received.resolver, host, 80, owner, &rejected),
                     RESOLVER_IARGS);
    host[255] = '\0';
    ck_assert_int_eq(resolver_submit(received.resolver, host, 80, owner, &received.id),
                     RESOLVER_OK);
    poll_until_received(s, &received);
    ck_assert_int_eq(received.result.gai_error, 0);
    freeaddrinfo(received.result.addrs);
    resolver_destroy(received.resolver);
    selector_destroy(s);
}
END_TEST

enum { BURST_JOBS = 64 };

struct burst {
    struct resolver *resolver;
    resolver_job_id ids[BURST_JOBS];
    bool taken[BURST_JOBS];
    size_t completed;
};

static void take_any_ready(struct selector_key *key) {
    struct burst *burst = key->data;
    size_t ready = 0;
    for (size_t i = 0; i < BURST_JOBS; i++) {
        struct resolver_result result;
        if (!burst->taken[i] &&
            resolver_take(burst->resolver, burst->ids[i], &result) == RESOLVER_OK) {
            ck_assert_int_eq(result.gai_error, 0);
            ck_assert_ptr_nonnull(result.addrs);
            freeaddrinfo(result.addrs);
            burst->taken[i] = true;
            ready++;
        }
    }
    ck_assert_uint_eq(ready, 1);
    burst->completed++;
}

/* NFR-001, NFR-012, NFR-016, criteria 52-54, 58: several workers complete jobs concurrently. */
START_TEST(several_workers_deliver_every_job_exactly_once) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct resolver_config config = {
        .workers = 4, .queue_capacity = BURST_JOBS, .lookup = controlled_lookup};
    struct burst burst = {.resolver = resolver_new(s, &config)};
    ck_assert_ptr_nonnull(burst.resolver);

    selector_id owner;
    const fd_handler handler = {.handle_block = take_any_ready};
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &burst, &owner), SELECTOR_SUCCESS);
    for (size_t i = 0; i < BURST_JOBS; i++) {
        ck_assert_int_eq(resolver_submit(burst.resolver, "127.0.0.1", (uint16_t)(1000 + i), owner,
                                         &burst.ids[i]),
                         RESOLVER_OK);
    }
    while (burst.completed < BURST_JOBS) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    }
    resolver_destroy(burst.resolver);
    selector_destroy(s);
}
END_TEST

/* NFR-012, criterion 50: NULL config takes the defaults; empty pools and no selector are refused.
 */
START_TEST(null_config_uses_defaults_and_empty_pools_are_rejected) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct resolver_config no_workers = {.workers = 0, .queue_capacity = 1};
    const struct resolver_config no_queue = {.workers = 1, .queue_capacity = 0};
    ck_assert_ptr_null(resolver_new(s, &no_workers));
    ck_assert_ptr_null(resolver_new(s, &no_queue));
    ck_assert_ptr_null(resolver_new(NULL, NULL));

    struct received received = {.resolver = resolver_new(s, NULL)};
    ck_assert_ptr_nonnull(received.resolver);
    selector_id owner;
    const fd_handler handler = {.handle_block = take_result};
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &received, &owner),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_submit(received.resolver, "127.0.0.1", 80, owner, &received.id),
                     RESOLVER_OK);
    poll_until_received(s, &received);
    ck_assert_int_eq(received.result.gai_error, 0);
    freeaddrinfo(received.result.addrs);
    resolver_destroy(received.resolver);
    selector_destroy(s);
}
END_TEST

/* NFR-017, criterion 56: an owner without handle_block gets its result freed and a warning. */
START_TEST(owner_without_block_handler_has_its_result_freed_and_logged) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct resolver_config config = {.workers = 1, .queue_capacity = 1};
    struct resolver *r = resolver_new(s, &config);
    ck_assert_ptr_nonnull(r);
    const fd_handler handler = {0};
    selector_id owner;
    resolver_job_id id;
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, NULL, &owner), SELECTOR_SUCCESS);
    int logs[2];
    ck_assert_int_eq(pipe(logs), 0);
    log_init("resolver-test", logs[1]);
    ck_assert_int_eq(resolver_submit(r, "127.0.0.1", 80, owner, &id), RESOLVER_OK);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_cancel(r, id), RESOLVER_STALE);
    ck_assert_int_eq(close(logs[1]), 0);
    log_init("socks5", STDERR_FILENO);
    char warning[LOG_LINE_MAX + 1];
    const ssize_t length = read(logs[0], warning, sizeof warning - 1);
    ck_assert_int_gt(length, 0);
    warning[length] = '\0';
    ck_assert_ptr_nonnull(strstr(warning, "warn: resolver result for descriptor 0 discarded"));
    ck_assert_int_eq(close(logs[0]), 0);
    resolver_destroy(r);
    selector_destroy(s);
}
END_TEST

static void ignore_result(struct selector_key *key) {
    unsigned *calls = key->data;
    (*calls)++;
}

START_TEST(unclaimed_results_are_released_and_shutdown_discards_jobs) {
    fd_selector s = selector_new(0);
    const struct resolver_config cfg = {.workers = 1, .queue_capacity = 2};
    ck_assert_ptr_nonnull(s);
    struct resolver *r = resolver_new(s, &cfg);
    ck_assert_ptr_nonnull(r);
    unsigned callbacks = 0;
    const fd_handler handler = {.handle_block = ignore_result};
    selector_id owner;
    resolver_job_id id;
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &callbacks, &owner),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_submit(r, "localhost", 80, owner, &id), RESOLVER_OK);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(callbacks, 1);
    ck_assert_int_eq(resolver_cancel(r, id), RESOLVER_STALE);
    ck_assert_int_eq(resolver_submit(r, "127.0.0.1", 80, owner, &id), RESOLVER_OK);
    ck_assert_int_eq(resolver_submit(r, "127.0.0.1", 81, owner, &id), RESOLVER_OK);
    resolver_destroy(r);
    ck_assert_uint_eq(callbacks, 1);
    selector_destroy(s);
}
END_TEST

static void destroy_in_callback(struct selector_key *key) {
    struct resolver **resolver = key->data;
    resolver_destroy(*resolver);
    *resolver = NULL;
}

/* FR-012, NFR-017 */
START_TEST(owner_can_request_shutdown_while_a_completion_is_being_delivered) {
    fd_selector s = selector_new(0);
    const struct resolver_config cfg = {.workers = 1, .queue_capacity = 2};
    ck_assert_ptr_nonnull(s);
    struct resolver *r = resolver_new(s, &cfg);
    ck_assert_ptr_nonnull(r);
    const fd_handler handler = {.handle_block = destroy_in_callback};
    selector_id owner;
    resolver_job_id id;
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &r, &owner), SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_submit(r, "127.0.0.1", 80, owner, &id), RESOLVER_OK);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_ptr_null(r);
    selector_destroy(s);
}
END_TEST

struct sequence {
    struct resolver *resolver;
    resolver_job_id ids[3];
    size_t next;
};

static void take_in_submission_order(struct selector_key *key) {
    struct sequence *sequence = key->data;
    ck_assert_uint_lt(sequence->next, sizeof sequence->ids / sizeof sequence->ids[0]);
    struct resolver_result result;
    ck_assert_int_eq(resolver_take(sequence->resolver, sequence->ids[sequence->next++], &result),
                     RESOLVER_OK);
    ck_assert_int_eq(result.gai_error, 0);
    ck_assert_ptr_nonnull(result.addrs);
    freeaddrinfo(result.addrs);
}

/* FR-005, FR-012, NFR-012, NFR-017 */
START_TEST(single_worker_delivers_in_fifo_order) {
    fd_selector s = selector_new(0);
    const struct resolver_config cfg = {
        .workers = 1, .queue_capacity = 2, .lookup = controlled_lookup};
    gates_entered = gates_opened = 0;
    ck_assert_ptr_nonnull(s);
    struct sequence sequence = {.resolver = resolver_new(s, &cfg)};
    ck_assert_ptr_nonnull(sequence.resolver);
    selector_id owner;
    const fd_handler handler = {.handle_block = take_in_submission_order};
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &sequence, &owner),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_submit(sequence.resolver, "hold", 80, owner, &sequence.ids[0]),
                     RESOLVER_OK);
    wait_for_gate(1);
    ck_assert_int_eq(resolver_submit(sequence.resolver, "127.0.0.1", 81, owner, &sequence.ids[1]),
                     RESOLVER_OK);
    ck_assert_int_eq(resolver_submit(sequence.resolver, "127.0.0.1", 82, owner, &sequence.ids[2]),
                     RESOLVER_OK);
    open_gate(1);
    while (sequence.next < 3) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    }
    resolver_destroy(sequence.resolver);
    selector_destroy(s);
}
END_TEST

static void *release_running_lookup(void *context) {
    (void)context;
    struct timespec delay = {.tv_nsec = 20000000};
    while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {
    }
    open_gate(1);
    return NULL;
}

START_TEST(shutdown_joins_a_running_lookup_and_ignores_queued_work) {
    fd_selector s = selector_new(0);
    const struct resolver_config cfg = {
        .workers = 1, .queue_capacity = 2, .lookup = controlled_lookup};
    gates_entered = gates_opened = 0;
    ck_assert_ptr_nonnull(s);
    struct resolver *r = resolver_new(s, &cfg);
    ck_assert_ptr_nonnull(r);
    unsigned callbacks = 0;
    const fd_handler handler = {.handle_block = ignore_result};
    selector_id owner;
    resolver_job_id id;
    ck_assert_int_eq(selector_register(s, 0, &handler, OP_NOOP, &callbacks, &owner),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(resolver_submit(r, "hold", 80, owner, &id), RESOLVER_OK);
    wait_for_gate(1);
    ck_assert_int_eq(resolver_submit(r, "127.0.0.1", 80, owner, &id), RESOLVER_OK);
    pthread_t helper;
    ck_assert_int_eq(pthread_create(&helper, NULL, release_running_lookup, NULL), 0);
    resolver_destroy(r);
    ck_assert_int_eq(pthread_join(helper, NULL), 0);
    ck_assert_uint_eq(callbacks, 0);
    selector_destroy(s);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("resolver");
    TCase *tc = tcase_create("jobs");
    tcase_add_test(tc, resolver_delivers_an_owned_address_result_exactly_once);
    tcase_add_test(tc,
                   queued_running_and_done_jobs_can_be_cancelled_without_delivering_stale_results);
    tcase_add_test(tc, zeroed_job_id_never_cancels_the_live_job_in_slot_zero);
    tcase_add_test(tc, host_length_is_bounded_at_255_bytes);
    tcase_add_test(tc, several_workers_deliver_every_job_exactly_once);
    tcase_add_test(tc, null_config_uses_defaults_and_empty_pools_are_rejected);
    tcase_add_test(tc, owner_without_block_handler_has_its_result_freed_and_logged);
    tcase_add_test(tc, unclaimed_results_are_released_and_shutdown_discards_jobs);
    tcase_add_test(tc, owner_can_request_shutdown_while_a_completion_is_being_delivered);
    tcase_add_test(tc, single_worker_delivers_in_fifo_order);
    tcase_add_test(tc, shutdown_joins_a_running_lookup_and_ignores_queued_work);
    suite_add_tcase(suite, tc);
    return suite;
}
