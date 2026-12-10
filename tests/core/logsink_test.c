#include "common/log.h"
#include "core/logsink.h"

#include "support/test_main.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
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
    ck_assert(fcntl(log_pipe[1], F_GETFL) & O_NONBLOCK);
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
    log_detach(LOG_DETACH_DISCARD);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

static volatile sig_atomic_t alarms;

static void count_alarm(int signal) {
    (void)signal;
    alarms++;
}

static size_t fill_pipe(int fd) {
    char padding[512];
    memset(padding, 'p', sizeof padding);
    size_t total = 0;
    ssize_t written;
    while ((written = write(fd, padding, sizeof padding)) > 0) {
        total += (size_t)written;
    }
    ck_assert_int_eq(written, -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    return total;
}

static void emit_large_lines(unsigned count) {
    char large[LOG_LINE_MAX * 2];
    memset(large, 'x', sizeof large - 1);
    large[sizeof large - 1] = '\0';
    for (unsigned i = 0; i < count; i++) {
        log_emit(LOG_LEVEL_INFO, "%s", large);
    }
}

/* Copies the pipe into `out` once the parent is blocked flushing into it. */
static void slow_reader(int in, int out) {
    const struct timespec delay = {.tv_sec = 1, .tv_nsec = 500000000L};
    char buf[4096];
    ssize_t count;
    (void)nanosleep(&delay, NULL);
    while ((count = read(in, buf, sizeof buf)) > 0) {
        if (write(out, buf, (size_t)count) != count) {
            _exit(1);
        }
    }
    _exit(count == 0 ? 0 : 1);
}

static char captured[256 * 1024];

/* Criteria 26, 28 (C-005, NFR-021) */
START_TEST(normal_detach_restores_blocking_and_flushes_the_whole_ring_through_a_signal) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const size_t baseline = selector_count(s);
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    log_init("socks5d", fds[1]);
    ck_assert_int_eq(logsink_attach(s, fds[1]), SELECTOR_SUCCESS);
    const size_t padding = fill_pipe(fds[1]);
    emit_large_lines(40);
    ck_assert(log_pending());

    FILE *out = tmpfile();
    ck_assert_ptr_nonnull(out);
    struct sigaction on_alarm = {.sa_handler = count_alarm}, previous;
    ck_assert_int_eq(sigemptyset(&on_alarm.sa_mask), 0);
    ck_assert_int_eq(sigaction(SIGALRM, &on_alarm, &previous), 0);
    alarms = 0;
    const pid_t child = fork();
    ck_assert_int_ge(child, 0);
    if (child == 0) {
        (void)close(fds[1]);
        slow_reader(fds[0], fileno(out));
    }
    ck_assert_int_eq(close(fds[0]), 0);
    (void)alarm(1);
    logsink_detach(s);
    (void)alarm(0);
    ck_assert_int_eq(alarms, 1);
    ck_assert(!log_pending());
    ck_assert_uint_eq(selector_count(s), baseline);
    ck_assert_int_eq(fcntl(fds[1], F_GETFL) & O_NONBLOCK, 0);
    ck_assert_int_eq(close(fds[1]), 0);
    int status;
    ck_assert_int_eq(waitpid(child, &status, 0), child);
    ck_assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    ck_assert_int_eq(sigaction(SIGALRM, &previous, NULL), 0);

    ck_assert_int_eq(fseek(out, 0, SEEK_SET), 0);
    const size_t used = fread(captured, 1, sizeof captured - 1, out);
    ck_assert_int_eq(fclose(out), 0);
    captured[used] = '\0';
    const size_t lines = LOG_RING_SIZE / LOG_LINE_MAX;
    ck_assert_uint_eq(strspn(captured, "p"), padding);
    for (size_t i = 0; i < lines; i++) {
        const char *line = captured + padding + i * LOG_LINE_MAX;
        ck_assert_int_eq(memcmp(line + LOG_LINE_MAX - 4, "...\n", 4), 0);
        ck_assert_ptr_eq(memchr(line, '\n', LOG_LINE_MAX), line + LOG_LINE_MAX - 1);
    }
    const char *notice = captured + padding + lines * LOG_LINE_MAX;
    ck_assert_ptr_nonnull(strstr(notice, " socks5d warn: 8 log lines dropped\n"));
    ck_assert_int_eq(captured[used - 1], '\n');
    ck_assert_ptr_eq(strchr(notice, '\n'), captured + used - 1);
    selector_destroy(s);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

/* Criteria 28, 59 (NFR-021) */
START_TEST(normal_detach_after_the_reader_closed_discards_and_restores_blocking) {
    struct sigaction ignore = {.sa_handler = SIG_IGN}, previous;
    ck_assert_int_eq(sigemptyset(&ignore.sa_mask), 0);
    ck_assert_int_eq(sigaction(SIGPIPE, &ignore, &previous), 0);
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const size_t baseline = selector_count(s);
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    log_init("socks5d", fds[1]);
    ck_assert_int_eq(logsink_attach(s, fds[1]), SELECTOR_SUCCESS);
    emit_large_lines(40);
    ck_assert_int_eq(close(fds[0]), 0);
    logsink_detach(s);
    ck_assert(!log_pending());
    ck_assert_uint_eq(selector_count(s), baseline);
    ck_assert_int_eq(fcntl(fds[1], F_GETFL) & O_NONBLOCK, 0);
    log_emit(LOG_LEVEL_INFO, "direct write to a closed pipe is ignored");
    ck_assert_int_eq(logsink_attach(s, fds[1]), SELECTOR_SUCCESS);
    logsink_detach(s);
    selector_destroy(s);
    ck_assert_int_eq(close(fds[1]), 0);
    ck_assert_int_eq(sigaction(SIGPIPE, &previous, NULL), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

/* Criterion 59 (C-005) */
START_TEST(an_invalid_descriptor_discards_the_ring_and_leaves_ring_mode) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const size_t baseline = selector_count(s);
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    log_init("socks5d", fds[1]);
    ck_assert_int_eq(logsink_attach(s, fds[1]), SELECTOR_SUCCESS);
    log_emit(LOG_LEVEL_INFO, "pending when the descriptor goes away");
    ck_assert_int_eq(close(fds[1]), 0);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert(!log_pending());
    ck_assert_uint_eq(selector_count(s), baseline);
    ck_assert_int_eq(logsink_attach(s, fds[1]), SELECTOR_IO);
    selector_destroy(s);
    ck_assert_int_eq(close(fds[0]), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

/* FR-012, NFR-021. The server's detach keeps the write nonblocking. */
START_TEST(shutdown_detach_restores_flags_after_selector_drain) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[0]), 0);
    log_init("audit", fds[1]);
    ck_assert_int_eq(logsink_attach(s, fds[1]), SELECTOR_SUCCESS);
    log_emit(LOG_LEVEL_INFO, "queued before shutdown");
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    logsink_detach_nowait(s);
    ck_assert(!log_pending());
    ck_assert_int_eq(fcntl(fds[1], F_GETFL) & O_NONBLOCK, 0);
    char observed[LOG_LINE_MAX + 1] = {0};
    ck_assert_int_gt(read(fds[0], observed, sizeof(observed) - 1), 0);
    ck_assert_ptr_nonnull(strstr(observed, "queued before shutdown"));
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    selector_destroy(s);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

/* FR-012, NFR-021. A sink without available capacity must detach promptly. */
START_TEST(shutdown_detach_with_no_sink_capacity_restores_flags) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    log_init("audit", fds[1]);
    ck_assert_int_eq(logsink_attach(s, fds[1]), SELECTOR_SUCCESS);
    (void)fill_pipe(fds[1]);
    log_emit(LOG_LEVEL_INFO, "queued before shutdown");
    ck_assert(log_pending());
    logsink_detach_nowait(s);
    ck_assert(!log_pending());
    ck_assert_int_eq(fcntl(fds[1], F_GETFL) & O_NONBLOCK, 0);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    selector_destroy(s);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("logsink");
    TCase *tc = tcase_create("selector");
    tcase_add_test(tc, shutdown_detach_with_no_sink_capacity_restores_flags);
    tcase_add_test(tc, shutdown_detach_restores_flags_after_selector_drain);
    tcase_add_test(tc, handler_output_waits_for_the_next_poll_and_the_sink_detaches_on_error);
    tcase_add_test(tc, full_pipe_and_full_ring_keep_whole_lines_and_report_drops);
    tcase_add_test(tc, normal_detach_restores_blocking_and_flushes_the_whole_ring_through_a_signal);
    tcase_add_test(tc, normal_detach_after_the_reader_closed_discards_and_restores_blocking);
    tcase_add_test(tc, an_invalid_descriptor_discards_the_ring_and_leaves_ring_mode);
    suite_add_tcase(suite, tc);
    return suite;
}
