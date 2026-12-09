#include "common/version.h"
#include "server/options.h"
#include "support/test_main.h"

#include <string.h>
#include <unistd.h>

/* BR-010, NFR-019, NFR-020, FR-061 */
START_TEST(defaults_and_all_runtime_options) {
    struct server_options options;
    struct seed_user seeds[3];
    char error[80];
    char program[] = "socks5d";
    char *defaults[] = {program, NULL};
    char user[] = "alice:pw";
    char admin[] = "bob:pw";
    char second[] = "cara:pw";
    char *arguments[] = {program, "-u", user,    "-l", "::", "-a", admin,  "-L", "::1",
                         "-N",    "-p", "65535", "-P", "1",  "-u", second, NULL};

    if (_i == 0) {
        ck_assert_int_eq(options_parse(1, defaults, &options, seeds, 3, error, sizeof(error)),
                         OPTIONS_RUN);
        ck_assert_ptr_null(options.socks_addr);
        ck_assert_uint_eq(options.socks_port, 1080);
        ck_assert_str_eq(options.mgmt_addr, "127.0.0.1");
        ck_assert_uint_eq(options.mgmt_port, 8080);
        ck_assert_uint_eq(options.seed.user_count, 0);
        ck_assert(options.seed.dissectors_enabled);
    } else {
        ck_assert_int_eq(options_parse(16, arguments, &options, seeds, 3, error, sizeof(error)),
                         OPTIONS_RUN);
        ck_assert_str_eq(options.socks_addr, "::");
        ck_assert_uint_eq(options.socks_port, 65535);
        ck_assert_str_eq(options.mgmt_addr, "::1");
        ck_assert_uint_eq(options.mgmt_port, 1);
        ck_assert_uint_eq(options.seed.user_count, 3);
        ck_assert(!options.seed.dissectors_enabled);
        ck_assert_ptr_eq(options.seed.users, seeds);
        ck_assert_ptr_eq(seeds[0].spec, user);
        ck_assert_ptr_eq(seeds[1].spec, admin);
        ck_assert_ptr_eq(seeds[2].spec, second);
        ck_assert_int_eq(seeds[0].role, USER_ROLE_USER);
        ck_assert_int_eq(seeds[1].role, USER_ROLE_ADMIN);
        ck_assert_int_eq(seeds[2].role, USER_ROLE_USER);
        ck_assert_str_eq(user, "alice:pw");
    }
    ck_assert_str_eq(error, "");
}
END_TEST

/* BR-010, NFR-013, NFR-019 */
START_TEST(invalid_options_return_usage_without_echoing_input) {
    static const char *const flags[] = {"-p", "-p", "-p", "-l", "-L", "-Z", "-P", "extra", "-a"};
    static const char *const values[] = {"0",  "65536", "x",  "example.org", "1.2.3",
                                         NULL, NULL,    NULL, "name:pass"};
    char program[] = "socks5d";
    char *args[] = {program, (char *)flags[_i], (char *)values[_i], NULL};
    char error[80];
    struct server_options out = {.socks_port = 99};
    ck_assert_int_eq(
        options_parse(values[_i] == NULL ? 2 : 3, args, &out, NULL, 0, error, sizeof(error)),
        OPTIONS_USAGE);
    ck_assert_uint_eq(out.socks_port, 99);
    ck_assert(error[0] != '\0');
    ck_assert_ptr_null(strstr(error, "name:pass"));
}
END_TEST

/* NFR-019, NFR-020 */
START_TEST(help_and_version_are_returned_to_the_caller) {
    char program[] = "socks5d";
    char *args[] = {program, _i == 0 ? "-h" : "-v", NULL};
    struct server_options out;
    char error[80];
    ck_assert_int_eq(options_parse(2, args, &out, NULL, 0, error, sizeof(error)),
                     _i == 0 ? OPTIONS_HELP : OPTIONS_VERSION);
    FILE *text = tmpfile();
    ck_assert_ptr_nonnull(text);
    if (_i == 0) {
        options_print_help(text);
    } else {
        options_print_version(text);
    }
    ck_assert_int_eq(fseek(text, 0, SEEK_SET), 0);
    char output[512] = {0};
    ck_assert_uint_gt(fread(output, 1, sizeof(output) - 1, text), 0);
    ck_assert(!ferror(text));
    ck_assert_int_eq(fclose(text), 0);
    if (_i == 0) {
        ck_assert_ptr_nonnull(strstr(output, "Usage: socks5d"));
        ck_assert_ptr_nonnull(strstr(output, "-a"));
    } else {
        ck_assert_str_eq(output, "socks5d " PROJECT_VERSION "\n");
    }
}
END_TEST

/* A wrapper can run Check without forking each test. */
static void reset_options(void) {
    optind = 1;
}

Suite *test_suite(void) {
    Suite *suite = suite_create("options");
    TCase *options = tcase_create("options");
    tcase_add_checked_fixture(options, reset_options, NULL);
    tcase_add_loop_test(options, defaults_and_all_runtime_options, 0, 2);
    tcase_add_loop_test(options, invalid_options_return_usage_without_echoing_input, 0, 9);
    tcase_add_loop_test(options, help_and_version_are_returned_to_the_caller, 0, 2);
    suite_add_tcase(suite, options);
    return suite;
}
