#include "common/log.h"

#include "support/test_main.h"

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

Suite *test_suite(void) {
    Suite *suite = suite_create("log");
    TCase *tc = tcase_create("direct");
    tcase_add_test(tc, direct_output_filters_levels_and_sanitizes_and_truncates_lines);
    tcase_add_test(tc, level_names_are_exact);
    suite_add_tcase(suite, tc);
    return suite;
}
