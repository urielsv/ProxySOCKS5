#include "common/log.h"
#include "core/logsink.h"

#include "support/test_main.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

static void emit_from_reader(struct selector_key *key) {
    char byte;
    ck_assert_int_eq(read(key->fd, &byte, 1), 1);
    unsigned *calls = key->data;
    (*calls)++;
    log_emit(LOG_LEVEL_INFO, "received a byte");
}

/* NFR-007, NFR-021, C-005 */
START_TEST(handler_output_waits_for_the_next_poll_and_the_sink_detaches_on_error) {
    fd_selector s = selector_new(0);
    int log_pipe[2], input[2];
    struct sigaction ignore = {.sa_handler = SIG_IGN}, previous;
    const fd_handler reader = {.handle_read = emit_from_reader};
    char line[LOG_LINE_MAX + 1];
    unsigned calls = 0;

    ck_assert_ptr_nonnull(s);
    const size_t baseline = selector_count(s);
    ck_assert_int_eq(sigemptyset(&ignore.sa_mask), 0);
    ck_assert_int_eq(sigaction(SIGPIPE, &ignore, &previous), 0);
    ck_assert_int_eq(pipe(log_pipe), 0);
    ck_assert_int_eq(pipe(input), 0);
    ck_assert_int_eq(selector_fd_set_nio(log_pipe[0]), 0);
    ck_assert_int_eq(selector_fd_set_nio(input[0]), 0);
    log_init("socks5d", log_pipe[1]);
    ck_assert_int_eq(logsink_attach(s, input[1]), SELECTOR_IARGS);
    ck_assert_int_eq(logsink_attach(s, log_pipe[1]), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, input[0], &reader, OP_READ, &calls, NULL),
                     SELECTOR_SUCCESS);

    ck_assert_int_eq(write(input[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert(log_pending());
    ck_assert_int_eq(read(log_pipe[0], line, sizeof line), -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert(!log_pending());
    const ssize_t count = read(log_pipe[0], line, sizeof line - 1);
    ck_assert_int_gt(count, 0);
    line[count] = '\0';
    ck_assert_ptr_nonnull(strstr(line, "socks5d info: received a byte\n"));

    char padding[512] = {0};
    while (write(log_pipe[1], padding, sizeof padding) > 0) {
    }
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    log_emit(LOG_LEVEL_INFO, "full sink");
    ck_assert_int_eq(write(input[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(calls, 2);
    ck_assert(log_pending());

    ck_assert_int_eq(close(log_pipe[0]), 0);
    log_emit(LOG_LEVEL_INFO, "broken sink");
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert(!log_pending());
    ck_assert_uint_eq(selector_count(s), baseline + 1);
    logsink_detach(s);
    selector_destroy(s);
    ck_assert_int_eq(close(log_pipe[1]), 0);
    ck_assert_int_eq(close(input[0]), 0);
    ck_assert_int_eq(close(input[1]), 0);
    ck_assert_int_eq(sigaction(SIGPIPE, &previous, NULL), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

static void count_notify(void *context) {
    unsigned *calls = context;
    (*calls)++;
}

START_TEST(full_pipe_and_full_ring_keep_whole_lines_and_report_drops) {
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[0]), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[1]), 0);
    log_init("socks5d", fds[1]);
    unsigned notifications = 0;
    log_attach(count_notify, &notifications);

    char padding[512];
    memset(padding, 'p', sizeof padding);
    ssize_t written;
    do {
        written = write(fds[1], padding, sizeof padding);
    } while (written > 0);
    ck_assert_int_eq(written, -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);

    char large[LOG_LINE_MAX * 2];
    memset(large, 'x', sizeof large - 1);
    large[sizeof large - 1] = '\0';
    for (unsigned i = 0; i < 40; i++) {
        log_emit(LOG_LEVEL_INFO, "%s", large);
    }
    ck_assert_uint_eq(notifications, 1);
    ck_assert_int_eq(log_drain(), LOG_DRAIN_MORE);
    ck_assert(log_pending());

    char buf[LOG_RING_SIZE + 1];
    ssize_t count;
    while ((count = read(fds[0], buf, sizeof buf)) > 0) {
        for (ssize_t i = 0; i < count; i++) {
            ck_assert_int_eq(buf[i], 'p');
        }
    }
    ck_assert_int_eq(count, -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    size_t used = 0;
    while (log_pending()) {
        ck_assert_int_ne(log_drain(), LOG_DRAIN_ERROR);
        while ((count = read(fds[0], buf + used, sizeof buf - used)) > 0) {
            used += (size_t)count;
            ck_assert_uint_lt(used, sizeof buf);
        }
        ck_assert_int_eq(count, -1);
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    }
    ck_assert_uint_eq(used, LOG_RING_SIZE);
    for (size_t offset = 0; offset < used; offset += LOG_LINE_MAX) {
        ck_assert_int_eq(memcmp(buf + offset + LOG_LINE_MAX - 4, "...\n", 4), 0);
    }

    log_emit(LOG_LEVEL_INFO, "resumed");
    ck_assert_uint_eq(notifications, 2);
    ck_assert_int_eq(log_drain(), LOG_DRAIN_EMPTY);
    count = read(fds[0], buf, sizeof buf - 1);
    ck_assert_int_gt(count, 0);
    buf[count] = '\0';
    ck_assert_ptr_nonnull(strstr(buf, "warn: 8 log lines dropped\n"));
    ck_assert_ptr_nonnull(strstr(buf, "info: resumed\n"));
    log_detach();
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("logsink");
    TCase *tc = tcase_create("selector");
    tcase_add_test(tc, handler_output_waits_for_the_next_poll_and_the_sink_detaches_on_error);
    tcase_add_test(tc, full_pipe_and_full_ring_keep_whole_lines_and_report_drops);
    suite_add_tcase(suite, tc);
    return suite;
}
