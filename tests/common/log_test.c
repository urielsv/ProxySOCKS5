#include "common/log.h"

#include "support/test_main.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* NFR-011, NFR-013, NFR-021 */
START_TEST(direct_output_filters_levels_and_sanitizes_and_truncates_lines) {
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    log_init("socks5d", fds[1]);
    ck_assert_int_eq(log_get_level(), LOG_LEVEL_INFO);
    log_emit(LOG_LEVEL_DEBUG, "hidden");
    log_emit(LOG_LEVEL_WARN, "peer\n\x1b\x7f");
    log_set_level(LOG_LEVEL_DEBUG);
    char long_message[2001];
    memset(long_message, 'x', sizeof long_message - 1);
    long_message[sizeof long_message - 1] = '\0';
    log_emit(LOG_LEVEL_DEBUG, "%s", long_message);
    ck_assert_int_eq(close(fds[1]), 0);

    char output[2 * LOG_LINE_MAX + 1];
    size_t used = 0;
    ssize_t count;
    while ((count = read(fds[0], output + used, sizeof output - 1 - used)) > 0) {
        used += (size_t)count;
    }
    ck_assert_int_eq(count, 0);
    ck_assert_int_eq(close(fds[0]), 0);
    output[used] = '\0';
    ck_assert_ptr_null(strstr(output, "hidden"));
    ck_assert_uint_eq(output[10], 'T');
    ck_assert_uint_eq(output[19], '.');
    ck_assert_str_eq(output + used - 4, "...\n");
    char *newline = strchr(output, '\n');
    ck_assert_ptr_nonnull(newline);
    ck_assert_uint_eq(used - (size_t)(newline + 1 - output), LOG_LINE_MAX);
    *newline = '\0';
    ck_assert_str_eq(output + 24, " socks5d warn: peer???");
    ck_assert_ptr_nonnull(strstr(newline + 1, " socks5d debug: "));
}
END_TEST

static void open_ring_pipe(int fds[2]) {
    ck_assert_int_eq(pipe(fds), 0);
    for (int i = 0; i < 2; i++) {
        const int flags = fcntl(fds[i], F_GETFL);
        ck_assert_int_ge(flags, 0);
        ck_assert_int_eq(fcntl(fds[i], F_SETFL, flags | O_NONBLOCK), 0);
    }
    log_init("socks5d", fds[1]);
    log_attach(NULL, NULL);
}

static size_t read_available(int fd, char *out, size_t used, size_t size) {
    ssize_t count;
    while ((count = read(fd, out + used, size - used)) > 0) {
        used += (size_t)count;
        ck_assert_uint_lt(used, size);
    }
    ck_assert_int_eq(count, -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    return used;
}

/* Drains the ring through the pipe, at most `limit` bytes past `used`. */
static size_t drain_into(int fd, char *out, size_t used, size_t size, size_t limit) {
    const size_t start = used;
    while (log_pending() && used - start < limit) {
        ck_assert_int_ne(log_drain(), LOG_DRAIN_ERROR);
        used = read_available(fd, out, used, size);
    }
    return used;
}

static size_t count_occurrences(const char *haystack, const char *needle) {
    size_t count = 0;
    for (const char *at = haystack; (at = strstr(at, needle)) != NULL; at++) {
        count++;
    }
    return count;
}

static char output[4 * LOG_RING_SIZE];

/* Criterion 26 (C-005, NFR-021, ADR-0010) */
START_TEST(a_line_that_fits_only_without_the_drop_report_is_dropped_too) {
    int fds[2];
    open_ring_pipe(fds);
    char large[LOG_LINE_MAX + 100];
    memset(large, 'x', sizeof large - 1);
    large[sizeof large - 1] = '\0';

    for (unsigned i = 0; i < LOG_RING_SIZE / LOG_LINE_MAX - 1; i++) {
        log_emit(LOG_LEVEL_INFO, "%s", large);
    }
    size_t used = drain_into(fds[0], output, 0, sizeof output, SIZE_MAX);
    /* The tail now sits LOG_LINE_MAX bytes before the end, so one drain frees exactly that. */
    for (unsigned i = 0; i < LOG_RING_SIZE / LOG_LINE_MAX; i++) {
        log_emit(LOG_LEVEL_INFO, "%s", large);
    }
    log_emit(LOG_LEVEL_INFO, "dropped: the ring is full");
    ck_assert_int_eq(log_drain(), LOG_DRAIN_MORE);
    log_emit(LOG_LEVEL_INFO, "%s", large);
    used = drain_into(fds[0], output, used, sizeof output, SIZE_MAX);
    log_emit(LOG_LEVEL_INFO, "resumed");
    used = drain_into(fds[0], output, used, sizeof output, SIZE_MAX);
    output[used] = '\0';

    ck_assert_uint_eq(count_occurrences(output, "...\n"), 2 * (LOG_RING_SIZE / LOG_LINE_MAX) - 1);
    ck_assert_ptr_null(strstr(output, "dropped: the ring is full"));
    const char *notice = strstr(output, " socks5d warn: 2 log lines dropped\n");
    ck_assert_ptr_nonnull(notice);
    ck_assert_ptr_nonnull(strstr(notice, " socks5d info: resumed\n"));
    log_detach(LOG_DETACH_DISCARD);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

enum { WRAP_BODY = 161, WRAP_LINE = 201 };

static void emit_numbered(unsigned seq) {
    char padding[WRAP_BODY - 11 + 1];
    memset(padding, 'y', sizeof padding - 1);
    padding[sizeof padding - 1] = '\0';
    log_emit(LOG_LEVEL_INFO, "line %05u %s", seq, padding);
}

/* Criteria 26, 27 (NFR-007, NFR-021) */
START_TEST(odd_lines_wrapping_the_ring_arrive_whole_and_in_order) {
    int fds[2];
    open_ring_pipe(fds);
    unsigned emitted = 0;
    while ((emitted + 1) * WRAP_LINE <= LOG_RING_SIZE) {
        emit_numbered(emitted++);
    }
    size_t used = drain_into(fds[0], output, 0, sizeof output, LOG_RING_SIZE / 2);
    ck_assert(log_pending());
    ck_assert_uint_ne(used % WRAP_LINE, 0);
    /* Refill what the partial drain freed, so the head wraps past the end of the ring. */
    while ((emitted + 1) * WRAP_LINE - used <= LOG_RING_SIZE) {
        emit_numbered(emitted++);
    }
    used = drain_into(fds[0], output, used, sizeof output, SIZE_MAX);
    output[used] = '\0';

    ck_assert_uint_eq(used, (size_t)emitted * WRAP_LINE);
    ck_assert_uint_gt(used, LOG_RING_SIZE);
    for (unsigned i = 0; i < emitted; i++) {
        const char *line = output + (size_t)i * WRAP_LINE;
        char expected[WRAP_LINE];
        ck_assert_int_eq(snprintf(expected, sizeof expected, "Z socks5d info: line %05u ", i), 27);
        ck_assert_int_eq(memcmp(line + 23, expected, 27), 0);
        for (size_t j = 23 + 27; j < WRAP_LINE - 1; j++) {
            ck_assert_int_eq(line[j], 'y');
        }
        ck_assert_int_eq(line[WRAP_LINE - 1], '\n');
    }
    log_detach(LOG_DETACH_DISCARD);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

/* Criterion 27 (NFR-007) */
START_TEST(drain_reports_a_closed_reader_until_the_ring_is_discarded) {
    struct sigaction ignore = {.sa_handler = SIG_IGN}, previous;
    ck_assert_int_eq(sigemptyset(&ignore.sa_mask), 0);
    ck_assert_int_eq(sigaction(SIGPIPE, &ignore, &previous), 0);
    int fds[2];
    open_ring_pipe(fds);
    ck_assert_int_eq(log_drain(), LOG_DRAIN_EMPTY);
    log_emit(LOG_LEVEL_INFO, "never read");
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(log_drain(), LOG_DRAIN_ERROR);
    ck_assert_int_eq(log_drain(), LOG_DRAIN_ERROR);
    ck_assert(log_pending());
    log_detach(LOG_DETACH_DISCARD);
    ck_assert(!log_pending());
    ck_assert_int_eq(log_drain(), LOG_DRAIN_EMPTY);
    ck_assert_int_eq(close(fds[1]), 0);
    ck_assert_int_eq(sigaction(SIGPIPE, &previous, NULL), 0);
    log_init("socks5", STDERR_FILENO);
}
END_TEST

START_TEST(level_names_are_exact) {
    enum log_level level = LOG_LEVEL_WARN;
    ck_assert(!log_level_parse("INFO", &level));
    ck_assert(!log_level_parse("", &level));
    ck_assert(!log_level_parse("warning", &level));
    ck_assert_int_eq(level, LOG_LEVEL_WARN);
    const char *names[] = {"error", "warn", "info", "debug"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        ck_assert(log_level_parse(names[i], &level));
        ck_assert_int_eq(level, (enum log_level)i);
        ck_assert_str_eq(log_level_name(level), names[i]);
    }
}
END_TEST

/* NFR-021: UTC ISO-8601 with milliseconds, program name sanitised and capped at 32 bytes */
START_TEST(timestamp_and_program_name_follow_the_line_format) {
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    char program[41];
    memset(program, 'p', sizeof program - 1);
    program[0] = '\x1b';
    program[sizeof program - 1] = '\0';
    log_init(program, fds[1]);
    log_emit(LOG_LEVEL_ERROR, "boom");
    ck_assert_int_eq(close(fds[1]), 0);

    char output[LOG_LINE_MAX + 1];
    const ssize_t count = read(fds[0], output, sizeof output - 1);
    ck_assert_int_gt(count, 0);
    ck_assert_int_eq(close(fds[0]), 0);
    output[count] = '\0';
    static const char shape[] = "dddd-dd-ddTdd:dd:dd.dddZ ";
    for (size_t i = 0; i < sizeof shape - 1; i++) {
        if (shape[i] == 'd') {
            ck_assert_msg(output[i] >= '0' && output[i] <= '9', "byte %zu is not a digit", i);
        } else {
            ck_assert_uint_eq(output[i], shape[i]);
        }
    }
    char expected[64];
    memset(expected, 'p', 32);
    expected[0] = '?';
    memcpy(expected + 32, " error: boom\n", sizeof " error: boom\n");
    ck_assert_str_eq(output + sizeof shape - 1, expected);
    log_init("socks5d", STDERR_FILENO);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("log");
    TCase *tc = tcase_create("direct");
    tcase_add_test(tc, direct_output_filters_levels_and_sanitizes_and_truncates_lines);
    tcase_add_test(tc, level_names_are_exact);
    tcase_add_test(tc, timestamp_and_program_name_follow_the_line_format);
    suite_add_tcase(suite, tc);
    TCase *ring = tcase_create("ring");
    tcase_add_test(ring, a_line_that_fits_only_without_the_drop_report_is_dropped_too);
    tcase_add_test(ring, odd_lines_wrapping_the_ring_arrive_whole_and_in_order);
    tcase_add_test(ring, drain_reports_a_closed_reader_until_the_ring_is_discarded);
    suite_add_tcase(suite, ring);
    return suite;
}
