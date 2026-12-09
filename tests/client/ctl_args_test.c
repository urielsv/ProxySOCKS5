#include "client/ctl_args.h"
#include "support/test_main.h"

#include <string.h>
#include <unistd.h>

static const char *environment(const char *name) {
    if (strcmp(name, "S5MP_USER") == 0) {
        return "root";
    }
    return strcmp(name, "S5MP_PASS") == 0 ? "env:secret" : NULL;
}

static const char *missing(const char *name) {
    (void)name;
    return NULL;
}

/* FR-053, NFR-011, NFR-013, ADR-0020 */
START_TEST(credentials_precedence_and_operands) {
    char *defaults[] = {"socks5ctl", "GET", "max-clients", NULL};
    char *explicit[] = {"socks5ctl", "-L",  "::1", "-P",   "65535",     "-u", "Alice:pass:word",
                        "USER",      "ADD", "bob", "user", "-password", NULL};
    struct ctl_args args;
    char error[80];
    if (_i == 0) {
        ck_assert_int_eq(ctl_args_parse(3, defaults, environment, &args, error, sizeof(error)), 0);
        ck_assert_str_eq(args.cred.user, "root");
        ck_assert_str_eq(args.cred.pass, "env:secret");
        ck_assert_uint_eq(args.line_len, 15);
        ck_assert_int_eq(memcmp(args.line, "GET max-clients", args.line_len), 0);
    } else {
        ck_assert_int_eq(ctl_args_parse(12, explicit, environment, &args, error, sizeof(error)), 0);
        ck_assert_str_eq(args.cred.user, "Alice");
        ck_assert_str_eq(args.cred.pass, "pass:word");
        ck_assert_int_eq(args.addr.ss_family, AF_INET6);
        ck_assert_uint_eq(args.line_len, strlen("USER ADD bob user -password"));
        ck_assert_int_eq(memcmp(args.line, "USER ADD bob user -password", args.line_len), 0);
    }
}
END_TEST

/* FR-053, NFR-013 */
START_TEST(invalid_arguments_are_usage_errors_without_passwords) {
    static const char *const flags[] = {"-L", "-P", "-P", "-u", "-u", "-Z", "-P"};
    static const char *const values[] = {
        "example.org", "0", "65536", "root:", "root:p\nsecret", "private-password", NULL};
    char *argv[] = {"socks5ctl", (char *)flags[_i], (char *)values[_i], "GET", "x", NULL};
    struct ctl_args args;
    memset(&args, 0xff, sizeof(args));
    char error[100];
    ck_assert_int_eq(
        ctl_args_parse(values[_i] == NULL ? 2 : 5, argv, environment, &args, error, sizeof(error)),
        -1);
    ck_assert(error[0] != 0);
    ck_assert_ptr_null(strstr(error, "secret"));
    ck_assert_ptr_null(strstr(error, "private-password"));
    ck_assert_uint_eq(args.cred.pass_len, 0);
}
END_TEST

/* FR-053, NFR-013 */
START_TEST(limits_and_missing_credentials) {
    char long_line[512];
    memset(long_line, 'x', sizeof(long_line));
    long_line[510] = 0;
    char *argv[] = {"ctl", long_line, NULL};
    struct ctl_args args;
    char error[80];
    ck_assert_int_eq(ctl_args_parse(2, argv, missing, &args, error, sizeof(error)), -1);
    optind = 1;
    ck_assert_int_eq(ctl_args_parse(2, argv, environment, &args, error, sizeof(error)), 0);
    ck_assert_uint_eq(args.line_len, 510);
    long_line[510] = 'x';
    long_line[511] = 0;
    optind = 1;
    ck_assert_int_eq(ctl_args_parse(2, argv, environment, &args, error, sizeof(error)), -1);
    char *bad[] = {"ctl", "GET\r\nQUIT", NULL};
    optind = 1;
    ck_assert_int_eq(ctl_args_parse(2, bad, environment, &args, error, sizeof(error)), -1);
    char *empty[] = {"ctl", NULL};
    optind = 1;
    ck_assert_int_eq(ctl_args_parse(1, empty, environment, &args, error, sizeof(error)), -1);
}
END_TEST

/* FR-053, NFR-019 */
START_TEST(help_version_and_multiline_commands) {
    char *argv[] = {"ctl", _i == 0 ? "-h" : "-v", NULL};
    struct ctl_args args;
    char error[80];
    ck_assert_int_eq(ctl_args_parse(2, argv, missing, &args, error, sizeof(error)), 0);
    ck_assert_int_eq(args.action, _i == 0 ? CTL_HELP : CTL_VERSION);
    ck_assert(ctl_command_multiline("  mEtRiCs users  ", 17));
    ck_assert(ctl_command_multiline("LOG 2", 5));
    ck_assert(!ctl_command_multiline("USER ADD x user pw", 18));
    ck_assert(!ctl_command_multiline("GET max-clients", 15));
}
END_TEST

/* NFR-013: individual credential limits do not override the combined LOGIN bound. */
START_TEST(combined_login_limit) {
    char credential[515];
    memset(credential, 'u', 255);
    credential[255] = ':';
    memset(credential + 256, 'p', 248);
    credential[504] = '\0';
    char *argv[] = {"ctl", "-u", credential, "USERS", NULL};
    struct ctl_args args;
    char error[80];
    ck_assert_int_eq(ctl_args_parse(4, argv, missing, &args, error, sizeof(error)), 0);
    ck_assert_uint_eq(args.cred.user_len, 255);
    ck_assert_uint_eq(args.cred.pass_len, 248);
    credential[504] = 'p';
    credential[505] = '\0';
    optind = 1;
    ck_assert_int_eq(ctl_args_parse(4, argv, missing, &args, error, sizeof(error)), -1);
    ck_assert_uint_eq(args.cred.pass_len, 0);
}
END_TEST

/* FR-054: -w is 1..3600 and cannot be combined with a command operand. */
START_TEST(watch_range_and_command_conflict) {
    char *interval[] = {"ctl", "-w", "3600", NULL};
    struct ctl_args args;
    char error[80];
    ck_assert_int_eq(ctl_args_parse(3, interval, environment, &args, error, sizeof(error)), 0);
    ck_assert_uint_eq(args.watch_s, 3600);
    ck_assert_uint_eq(args.line_len, 0);
    static const char *const rejected[] = {"0", "3601", "60s"};
    for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
        char *argv[] = {"ctl", "-w", (char *)rejected[i], NULL};
        optind = 1;
        memset(&args, 0xff, sizeof(args));
        ck_assert_int_eq(ctl_args_parse(3, argv, environment, &args, error, sizeof(error)), -1);
        ck_assert_uint_eq(args.cred.pass_len, 0);
        ck_assert_ptr_null(strstr(error, "env:secret"));
    }
    char *conflict[] = {"ctl", "-w", "2", "USERS", NULL};
    optind = 1;
    ck_assert_int_eq(ctl_args_parse(4, conflict, missing, &args, error, sizeof(error)), -1);
    ck_assert_uint_eq(args.cred.pass_len, 0);
    ck_assert(strstr(error, "command") != NULL);
}
END_TEST

static void reset_options(void) {
    optind = 1;
}

Suite *test_suite(void) {
    Suite *suite = suite_create("ctl_args");
    TCase *args = tcase_create("arguments");
    tcase_add_checked_fixture(args, reset_options, NULL);
    tcase_add_loop_test(args, credentials_precedence_and_operands, 0, 2);
    tcase_add_loop_test(args, invalid_arguments_are_usage_errors_without_passwords, 0, 7);
    tcase_add_test(args, limits_and_missing_credentials);
    tcase_add_test(args, combined_login_limit);
    tcase_add_loop_test(args, help_version_and_multiline_commands, 0, 2);
    tcase_add_test(args, watch_range_and_command_conflict);
    suite_add_tcase(suite, args);
    return suite;
}
