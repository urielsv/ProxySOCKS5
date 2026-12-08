#include "common/cli.h"

#include "common/util.h"
#include "support/test_main.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

/* NFR-013, NFR-019 */
START_TEST(port_requires_decimal_digits_within_the_port_range) {
    static const struct {
        const char *input;
        enum cli_status status;
    } invalid[] = {
        {"0", CLI_ERANGE},   {"65536", CLI_ERANGE}, {"-1", CLI_EFORMAT},
        {"+1", CLI_EFORMAT}, {" 1", CLI_EFORMAT},   {"1 ", CLI_EFORMAT},
        {"1x", CLI_EFORMAT}, {"", CLI_EEMPTY},      {"999999999999999999999999999999", CLI_ERANGE},
    };

    uint16_t port = 42;
    for (size_t i = 0; i < ARRAY_LEN(invalid); i++) {
        ck_assert_int_eq(cli_parse_port(invalid[i].input, &port), invalid[i].status);
        ck_assert_uint_eq(port, 42);
    }

    errno = ERANGE;
    ck_assert_int_eq(cli_parse_port("1", &port), CLI_OK);
    ck_assert_uint_eq(port, 1);
    ck_assert_int_eq(cli_parse_port("65535", &port), CLI_OK);
    ck_assert_uint_eq(port, 65535);
}
END_TEST

/* NFR-013 */
START_TEST(uint_uses_inclusive_bounds_and_rejects_overflow) {
    unsigned long value = 77;
    ck_assert_int_eq(cli_parse_uint("000", 0, 0, &value), CLI_OK);
    ck_assert_uint_eq(value, 0);
    ck_assert_int_eq(cli_parse_uint("4", 4, 7, &value), CLI_OK);
    ck_assert_uint_eq(value, 4);
    ck_assert_int_eq(cli_parse_uint("7", 4, 7, &value), CLI_OK);
    ck_assert_uint_eq(value, 7);

    ck_assert_int_eq(cli_parse_uint("3", 4, 7, &value), CLI_ERANGE);
    ck_assert_int_eq(cli_parse_uint("8", 4, 7, &value), CLI_ERANGE);
    ck_assert_int_eq(cli_parse_uint("4", 7, 4, &value), CLI_ERANGE);
    ck_assert_int_eq(cli_parse_uint("\t7", 4, 7, &value), CLI_EFORMAT);
    ck_assert_uint_eq(value, 7);

    char limit[sizeof(unsigned long) * CHAR_BIT + 2];
    const int length = snprintf(limit, sizeof limit, "%lu", ULONG_MAX);
    ck_assert(length > 0 && (size_t)length + 1 < sizeof limit);
    errno = ERANGE;
    ck_assert_int_eq(cli_parse_uint(limit, 0, ULONG_MAX, &value), CLI_OK);
    ck_assert(value == ULONG_MAX);

    limit[length] = '0';
    limit[length + 1] = '\0';
    value = 7;
    ck_assert_int_eq(cli_parse_uint(limit, 0, ULONG_MAX, &value), CLI_ERANGE);
    ck_assert_uint_eq(value, 7);
}
END_TEST

/* FR-010, NFR-013, NFR-020 */
START_TEST(credentials_split_once_and_leave_the_argument_unchanged) {
    char arg[] = "user:two:words \t\x80";
    const char original[] = "user:two:words \t\x80";
    const char password[] = "two:words \t\x80";
    struct cli_credentials credentials;

    ck_assert_int_eq(cli_parse_credentials(arg, &credentials), CLI_OK);
    ck_assert_str_eq(arg, original);
    ck_assert_str_eq(credentials.user, "user");
    ck_assert_str_eq(credentials.pass, password);
    ck_assert_uint_eq(credentials.user_len, 4);
    ck_assert_uint_eq(credentials.pass_len, sizeof password - 1);

    arg[0] = 'U';
    arg[5] = 'T';
    ck_assert_str_eq(credentials.user, "user");
    ck_assert_str_eq(credentials.pass, password);
}
END_TEST

/* FR-010, NFR-013 */
START_TEST(credentials_reject_invalid_arguments_without_changing_output) {
    static const struct {
        const char *input;
        enum cli_status status;
    } invalid[] = {
        {"", CLI_EEMPTY},
        {"user", CLI_EFORMAT},
        {":pass", CLI_EEMPTY},
        {"user:", CLI_EEMPTY},
        {"u ser:pass", CLI_ECHARSET},
        {"u\tser:pass", CLI_ECHARSET},
        {"u\x7f:pass", CLI_ECHARSET},
        {"u\x80:pass", CLI_ECHARSET},
    };
    struct cli_credentials credentials = {.user = "existing", .pass = "value"};
    unsigned char original[sizeof credentials];
    memcpy(original, &credentials, sizeof original);

    for (size_t i = 0; i < ARRAY_LEN(invalid); i++) {
        ck_assert_int_eq(cli_parse_credentials(invalid[i].input, &credentials), invalid[i].status);
        ck_assert_int_eq(memcmp(original, &credentials, sizeof original), 0);
    }
}
END_TEST

/* FR-010, NFR-013 */
START_TEST(credentials_allow_255_bytes_and_reject_256_in_either_field) {
    char arg[2 * CLI_CRED_MAX + 3];
    struct cli_credentials credentials;
    memset(arg, 'a', sizeof arg);
    arg[CLI_CRED_MAX] = ':';
    arg[2 * CLI_CRED_MAX + 1] = '\0';

    ck_assert_int_eq(cli_parse_credentials(arg, &credentials), CLI_OK);
    ck_assert_uint_eq(strlen(credentials.user), CLI_CRED_MAX);
    ck_assert_uint_eq(strlen(credentials.pass), CLI_CRED_MAX);
    ck_assert_uint_eq(credentials.user_len, CLI_CRED_MAX);
    ck_assert_uint_eq(credentials.pass_len, CLI_CRED_MAX);

    arg[2 * CLI_CRED_MAX + 1] = 'a';
    arg[2 * CLI_CRED_MAX + 2] = '\0';
    ck_assert_int_eq(cli_parse_credentials(arg, &credentials), CLI_ETOOLONG);

    arg[CLI_CRED_MAX] = 'a';
    arg[CLI_CRED_MAX + 1] = ':';
    ck_assert_int_eq(cli_parse_credentials(arg, &credentials), CLI_ETOOLONG);
    ck_assert_uint_eq(credentials.user_len, CLI_CRED_MAX);
    ck_assert_uint_eq(credentials.pass_len, CLI_CRED_MAX);
}
END_TEST

/* NFR-013 */
START_TEST(username_validation_uses_length_and_visible_ascii) {
    char max_length[CLI_CRED_MAX + 1];
    memset(max_length, 'a', sizeof max_length);
    ck_assert(!cli_username_valid(max_length, 0));
    ck_assert(cli_username_valid(max_length, CLI_CRED_MAX));
    ck_assert(!cli_username_valid(max_length, sizeof max_length));

    for (unsigned code = 0; code <= UINT8_MAX; code++) {
        const unsigned char byte = (unsigned char)code;
        const bool valid = code >= 0x21 && code <= 0x7e && code != ':';
        ck_assert_msg(cli_username_valid((const char *)&byte, 1) == valid, "byte 0x%02x", code);
    }
}
END_TEST

/* NFR-019, NFR-020 */
START_TEST(status_messages_are_fixed_and_cover_each_result) {
    ck_assert_str_eq(cli_strerror(CLI_OK), "success");
    ck_assert_str_eq(cli_strerror(CLI_EEMPTY), "empty value");
    ck_assert_str_eq(cli_strerror(CLI_EFORMAT), "invalid format");
    ck_assert_str_eq(cli_strerror(CLI_ERANGE), "value out of range");
    ck_assert_str_eq(cli_strerror(CLI_ETOOLONG), "value too long");
    ck_assert_str_eq(cli_strerror(CLI_ECHARSET), "invalid username character");
    ck_assert_str_eq(cli_strerror((enum cli_status)99), "unknown CLI status");
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("cli");
    TCase *validation = tcase_create("validation");
    tcase_add_test(validation, port_requires_decimal_digits_within_the_port_range);
    tcase_add_test(validation, uint_uses_inclusive_bounds_and_rejects_overflow);
    tcase_add_test(validation, credentials_split_once_and_leave_the_argument_unchanged);
    tcase_add_test(validation, credentials_reject_invalid_arguments_without_changing_output);
    tcase_add_test(validation, credentials_allow_255_bytes_and_reject_256_in_either_field);
    tcase_add_test(validation, username_validation_uses_length_and_visible_ascii);
    tcase_add_test(validation, status_messages_are_fixed_and_cover_each_result);
    suite_add_tcase(suite, validation);
    return suite;
}
