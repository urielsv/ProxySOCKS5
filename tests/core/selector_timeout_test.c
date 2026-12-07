#include "core/selector.h"

#include "support/test_main.h"

#include <errno.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct deadlines {
    int order[3];
    size_t count;
};

static void expire(struct selector_key *key) {
    struct deadlines *events = key->data;
    ck_assert_uint_lt(events->count, sizeof events->order / sizeof events->order[0]);
    events->order[events->count++] = key->fd;
}

static void read_and_rearm(struct selector_key *key) {
    char byte;
    ck_assert_int_eq(read(key->fd, &byte, 1), 1);
    ck_assert_int_eq(selector_set_interest_key(key, OP_NOOP), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_timeout(key->s, key->fd, 20), SELECTOR_SUCCESS);
}

/* NFR-008, ADR-0017, ADR-0021 */
START_TEST(deadlines_wake_poll_even_with_no_io_interest_and_fire_once) {
    fd_selector s = selector_new(0);
    int a[2], b[2], c[2];
    struct deadlines events = {0};
    const fd_handler timer = {.handle_timeout = expire};
    const fd_handler missing = {0};
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(pipe(a), 0);
    ck_assert_int_eq(pipe(b), 0);
    ck_assert_int_eq(pipe(c), 0);
    ck_assert_int_eq(selector_register(s, a[0], &timer, OP_NOOP, &events, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, b[0], &timer, OP_NOOP, &events, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, c[0], &missing, OP_NOOP, NULL, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_timeout(s, -1, 1), SELECTOR_IARGS);
    ck_assert_int_eq(selector_set_timeout(s, 900000, 1), SELECTOR_NOTREG);
    ck_assert_int_eq(selector_set_timeout(s, c[0], 1), SELECTOR_IARGS);
    ck_assert_int_eq(selector_set_timeout(s, a[0], 20), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_timeout(s, b[0], 40), SELECTOR_SUCCESS);
    for (unsigned i = 0; i < 4 && events.count < 2; i++) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    }
    ck_assert_uint_eq(events.count, 2);
    ck_assert_int_eq(events.order[0], a[0]);
    ck_assert_int_eq(events.order[1], b[0]);

    ck_assert_int_eq(selector_set_timeout(s, a[0], 1), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_timeout(s, a[0], 0), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_timeout(s, b[0], 10), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(events.count, 3);
    ck_assert_int_eq(events.order[2], b[0]);
    selector_destroy(s);
    ck_assert_int_eq(close(a[0]), 0);
    ck_assert_int_eq(close(a[1]), 0);
    ck_assert_int_eq(close(b[0]), 0);
    ck_assert_int_eq(close(b[1]), 0);
    ck_assert_int_eq(close(c[0]), 0);
    ck_assert_int_eq(close(c[1]), 0);
}
END_TEST

START_TEST(io_dispatch_can_replace_an_expired_deadline_before_timeout_dispatch) {
    fd_selector s = selector_new(0);
    int fds[2];
    struct deadlines events = {0};
    const fd_handler handler = {.handle_read = read_and_rearm, .handle_timeout = expire};
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[0]), 0);
    ck_assert_int_eq(selector_register(s, fds[0], &handler, OP_READ, &events, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_timeout(s, fds[0], 1), SELECTOR_SUCCESS);
    struct timespec delay = {.tv_nsec = 3000000};
    while (nanosleep(&delay, &delay) < 0) {
        ck_assert_int_eq(errno, EINTR);
    }
    ck_assert_int_eq(write(fds[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(events.count, 0);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(events.count, 1);
    selector_destroy(s);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

static void receive_wakeup(struct selector_key *key) {
    char byte;
    ck_assert_int_eq(read(key->fd, &byte, 1), 1);
    unsigned *calls = key->data;
    (*calls)++;
}

/* NFR-006, NFR-008 */
START_TEST(without_deadlines_one_poll_waits_until_io_is_ready) {
    fd_selector s = selector_new(0);
    int fds[2];
    unsigned calls = 0;
    const fd_handler handler = {.handle_read = receive_wakeup};
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[0]), 0);
    ck_assert_int_eq(selector_register(s, fds[0], &handler, OP_READ, &calls, NULL),
                     SELECTOR_SUCCESS);

    pid_t child = fork();
    ck_assert_int_ge(child, 0);
    if (child == 0) {
        struct timespec delay = {.tv_nsec = 20000000};
        while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {
        }
        _exit(write(fds[1], "x", 1) == 1 ? 0 : 1);
    }
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    int status;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    ck_assert_int_eq(waited, child);
    ck_assert(WIFEXITED(status));
    ck_assert_int_eq(WEXITSTATUS(status), 0);
    ck_assert_uint_eq(calls, 1);
    selector_destroy(s);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("selector deadlines");
    TCase *tc = tcase_create("timeouts");
    tcase_add_test(tc, deadlines_wake_poll_even_with_no_io_interest_and_fire_once);
    tcase_add_test(tc, io_dispatch_can_replace_an_expired_deadline_before_timeout_dispatch);
    tcase_add_test(tc, without_deadlines_one_poll_waits_until_io_is_ready);
    suite_add_tcase(suite, tc);
    return suite;
}
