#include "core/selector.h"

#include "support/test_main.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define TEST_THREAD_SANITIZER
#endif
#endif

static fd_selector signal_selector;

static void wake_on_signal(int signum) {
    (void)signum;
    selector_wake(signal_selector);
}

struct wake_context {
    fd_selector selector;
    pthread_t loop;
    unsigned calls;
    bool from_signal;
};

static void count_wake(void *context) {
    struct wake_context *ctx = context;
    ctx->calls++;
}

static void *wake_loop(void *context) {
    struct wake_context *ctx = context;
    struct timespec delay = {.tv_nsec = 20000000};
    while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {
    }
    if (ctx->from_signal) {
        if (pthread_kill(ctx->loop, SIGUSR1) != 0) {
            return ctx;
        }
    } else {
        selector_wake(ctx->selector);
    }
    return NULL;
}

/* FR-012, NFR-017, ADR-0003, criterion 41: one select runs the handler, even after EINTR. */
START_TEST(wake_from_a_worker_or_signal_runs_callback_on_the_loop) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    ck_assert_uint_eq(selector_count(s), 1);
    struct sigaction action = {.sa_handler = wake_on_signal}, old;
    ck_assert_int_eq(sigemptyset(&action.sa_mask), 0);
    signal_selector = s;
    ck_assert_int_eq(sigaction(SIGUSR1, &action, &old), 0);
    struct wake_context ctx = {.selector = s, .loop = pthread_self()};
    ck_assert_int_eq(selector_set_wake_handler(s, count_wake, &ctx), SELECTOR_SUCCESS);
    for (unsigned iteration = 0; iteration < 2; iteration++) {
        ctx.from_signal = iteration == 1;
        pthread_t worker;
        ck_assert_int_eq(pthread_create(&worker, NULL, wake_loop, &ctx), 0);
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
        void *result;
        ck_assert_int_eq(pthread_join(worker, &result), 0);
        ck_assert_ptr_null(result);
#if defined(__SANITIZE_THREAD__) || defined(TEST_THREAD_SANITIZER)
        /* TSan can defer the signal handler until after the EINTR recovery poll. */
        if (ctx.from_signal && ctx.calls == iteration) {
            ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
        }
#endif
        ck_assert_uint_eq(ctx.calls, iteration + 1);
    }
    ck_assert_int_eq(sigaction(SIGUSR1, &old, NULL), 0);
    signal_selector = NULL;
    selector_destroy(s);
}
END_TEST

/* ADR-0003, FR-012: a saturated pipe coalesces wake requests. */
START_TEST(wake_keeps_errno_and_does_not_block_when_the_pipe_is_full) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    struct wake_context ctx = {.selector = s};
    ck_assert_int_eq(selector_set_wake_handler(s, count_wake, &ctx), SELECTOR_SUCCESS);
    for (unsigned i = 0; i < 100000; i++) {
        errno = EDOM;
        selector_wake(s);
        ck_assert_int_eq(errno, EDOM);
    }
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(ctx.calls, 1);
    selector_destroy(s);
}
END_TEST

/* FR-012, ADR-0004: one resolver per selector, so a second wake handler is rejected. */
START_TEST(a_second_wake_handler_is_rejected_until_cleared) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    struct wake_context first = {.selector = s}, second = {.selector = s};
    ck_assert_int_eq(selector_set_wake_handler(s, count_wake, &first), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_wake_handler(s, count_wake, &second), SELECTOR_IARGS);
    selector_wake(s);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(first.calls, 1);
    ck_assert_uint_eq(second.calls, 0);
    ck_assert_int_eq(selector_set_wake_handler(s, NULL, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_wake_handler(s, count_wake, &second), SELECTOR_SUCCESS);
    selector_destroy(s);
}
END_TEST

static void count_block(struct selector_key *key) {
    unsigned *calls = key->data;
    (*calls)++;
}

/* NFR-017, ADR-0004, criterion 42: a reused descriptor's old id gets SELECTOR_STALE. */
START_TEST(block_notifications_only_dispatch_to_the_live_owner) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int fds[2];
    unsigned calls = 0;
    selector_id old, current;
    const fd_handler handler = {.handle_block = count_block};
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(selector_register(s, fds[0], &handler, OP_NOOP, &calls, &old),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_unregister_fd(s, fds[0]), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, fds[0], &handler, OP_NOOP, &calls, &current),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_notify_block(s, old), SELECTOR_STALE);
    ck_assert_uint_eq(calls, 0);
    ck_assert_int_eq(selector_notify_block(s, current), SELECTOR_SUCCESS);
    ck_assert_uint_eq(calls, 1);
    selector_destroy(s);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("selector wake");
    TCase *tc = tcase_create("notifications");
    tcase_add_test(tc, wake_from_a_worker_or_signal_runs_callback_on_the_loop);
    tcase_add_test(tc, block_notifications_only_dispatch_to_the_live_owner);
    tcase_add_test(tc, wake_keeps_errno_and_does_not_block_when_the_pipe_is_full);
    tcase_add_test(tc, a_second_wake_handler_is_rejected_until_cleared);
    suite_add_tcase(suite, tc);
    return suite;
}
