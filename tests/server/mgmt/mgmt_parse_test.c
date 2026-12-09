#include "common/s5mp.h"
#include "common/version.h"
#include "server/mgmt/mgmt_parse.h"
#include "support/test_main.h"

#include <string.h>

static void assert_slice(struct mgmt_slice slice, const char *expected) {
    ck_assert_uint_eq(slice.len, strlen(expected));
    ck_assert_int_eq(memcmp(slice.ptr, expected, slice.len), 0);
}

/* FR-050, NFR-003, NFR-013 */
START_TEST(protocol_constants_and_every_command_grammar) {
    ck_assert_str_eq(S5MP_VERSION_TOKEN, "S5MP/1");
    ck_assert_str_eq(PROJECT_VERSION, "1.0.0");
    ck_assert_uint_eq(S5MP_DEFAULT_PORT, 8080);
    ck_assert_uint_eq(S5MP_LINE_MAX, 512);
    ck_assert_uint_eq(S5MP_REPLY_TEXT_MAX, 1024);
    ck_assert_uint_eq(S5MP_BODY_LINES_MAX, 1000);
    ck_assert_uint_eq(S5MP_CRED_MAX, 255);

    static const struct {
        const char *text;
        enum mgmt_cmd_kind kind;
        size_t argc;
        bool arity_ok;
        bool before_login;
    } cases[] = {
        {"LOGIN root pw", MGMT_CMD_LOGIN, 2, true, true},
        {"LOGIN root", MGMT_CMD_LOGIN, 1, false, true},
        {"LOGIN root pw more", MGMT_CMD_LOGIN, 2, true, true},
        {"HELP", MGMT_CMD_HELP, 0, true, true},
        {"HELP x", MGMT_CMD_HELP, 1, false, true},
        {"QUIT", MGMT_CMD_QUIT, 0, true, true},
        {"QUIT x", MGMT_CMD_QUIT, 1, false, true},
        {"METRICS", MGMT_CMD_METRICS, 0, true, false},
        {"METRICS x", MGMT_CMD_METRICS, 1, false, false},
        {"METRICS USERS", MGMT_CMD_METRICS_USERS, 0, true, false},
        {"METRICS USERS x", MGMT_CMD_METRICS_USERS, 1, false, false},
        {"USERS", MGMT_CMD_USERS, 0, true, false},
        {"USERS x", MGMT_CMD_USERS, 1, false, false},
        {"USER ADD root admin pw", MGMT_CMD_USER_ADD, 3, true, false},
        {"USER ADD root admin", MGMT_CMD_USER_ADD, 2, false, false},
        {"USER ADD root admin pw more", MGMT_CMD_USER_ADD, 3, true, false},
        {"USER DEL root", MGMT_CMD_USER_DEL, 1, true, false},
        {"USER DEL", MGMT_CMD_USER_DEL, 0, false, false},
        {"USER DEL root x", MGMT_CMD_USER_DEL, 2, false, false},
        {"USER PASSWD root pw", MGMT_CMD_USER_PASSWD, 2, true, false},
        {"USER PASSWD root", MGMT_CMD_USER_PASSWD, 1, false, false},
        {"USER PASSWD root pw more", MGMT_CMD_USER_PASSWD, 2, true, false},
        {"USER ROLE root admin", MGMT_CMD_USER_ROLE, 2, true, false},
        {"USER ROLE root", MGMT_CMD_USER_ROLE, 1, false, false},
        {"USER ROLE root admin x", MGMT_CMD_USER_ROLE, 3, false, false},
        {"SETTINGS", MGMT_CMD_SETTINGS, 0, true, false},
        {"SETTINGS x", MGMT_CMD_SETTINGS, 1, false, false},
        {"GET key", MGMT_CMD_GET, 1, true, false},
        {"GET", MGMT_CMD_GET, 0, false, false},
        {"GET a b c d", MGMT_CMD_GET, 4, false, false},
        {"SET key value", MGMT_CMD_SET, 2, true, false},
        {"SET key", MGMT_CMD_SET, 1, false, false},
        {"SET key value x", MGMT_CMD_SET, 3, false, false},
        {"LOG", MGMT_CMD_LOG, 0, true, false},
        {"LOG 1", MGMT_CMD_LOG, 1, true, false},
        {"LOG 1 x", MGMT_CMD_LOG, 2, false, false},
        {"CREDS", MGMT_CMD_CREDS, 0, true, false},
        {"CREDS 1", MGMT_CMD_CREDS, 1, true, false},
        {"CREDS 1 x", MGMT_CMD_CREDS, 2, false, false},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct mgmt_command cmd;
        ck_assert_int_eq(mgmt_parse(cases[i].text, strlen(cases[i].text), &cmd), MGMT_PARSE_OK);
        ck_assert_int_eq(cmd.kind, cases[i].kind);
        ck_assert_uint_eq(cmd.argc, cases[i].argc);
        ck_assert_int_eq(cmd.arity_ok, cases[i].arity_ok);
        ck_assert_int_eq(mgmt_command_allowed_before_login(cmd.kind), cases[i].before_login);
    }
}
END_TEST

/* FR-030, FR-050, NFR-013 */
START_TEST(keyword_case_folding_and_password_spaces) {
    const char login[] = "  lOgIn   ROOT  two  spaces ";
    const char add[] = "  uSeR  aDd   Alice   Admin  p w ";
    const char passwd[] = "user PASSwd Alice   ";
    const char set[] = "  sEt   MAX-CLIENTS   On   ";
    struct mgmt_command cmd;

    ck_assert_int_eq(mgmt_parse(login, sizeof(login) - 1, &cmd), MGMT_PARSE_OK);
    ck_assert_int_eq(cmd.kind, MGMT_CMD_LOGIN);
    assert_slice(cmd.argv[0], "ROOT");
    assert_slice(cmd.argv[1], " two  spaces ");

    ck_assert_int_eq(mgmt_parse(add, sizeof(add) - 1, &cmd), MGMT_PARSE_OK);
    ck_assert_int_eq(cmd.kind, MGMT_CMD_USER_ADD);
    assert_slice(cmd.argv[0], "Alice");
    assert_slice(cmd.argv[1], "Admin");
    assert_slice(cmd.argv[2], " p w ");

    ck_assert_int_eq(mgmt_parse(passwd, sizeof(passwd) - 1, &cmd), MGMT_PARSE_OK);
    ck_assert_int_eq(cmd.kind, MGMT_CMD_USER_PASSWD);
    assert_slice(cmd.argv[1], "  ");

    ck_assert_int_eq(mgmt_parse(set, sizeof(set) - 1, &cmd), MGMT_PARSE_OK);
    ck_assert_int_eq(cmd.kind, MGMT_CMD_SET);
    ck_assert_uint_eq(cmd.argc, 2);
    assert_slice(cmd.argv[0], "MAX-CLIENTS");
    assert_slice(cmd.argv[1], "On");

    const char span[] = {'m', 'E', 't', 'r', 'i', 'c', 's', ' ', 'U', 's', 'E', 'r', 'S'};
    ck_assert_int_eq(mgmt_parse(span, sizeof(span), &cmd), MGMT_PARSE_OK);
    ck_assert_int_eq(cmd.kind, MGMT_CMD_METRICS_USERS);
}
END_TEST

/* NFR-013 */
START_TEST(malformed_lines_and_unknown_commands_are_distinguished) {
    struct mgmt_command cmd;
    static const char *const syntax[] = {"", "   ", "USER  ", "FOO\r x", "HELP\n"};
    for (size_t i = 0; i < sizeof(syntax) / sizeof(syntax[0]); i++) {
        ck_assert_int_eq(mgmt_parse(syntax[i], strlen(syntax[i]), &cmd), MGMT_PARSE_SYNTAX);
    }
    const char nul[] = {'H', 'E', 'L', 'P', '\0', 'x'};
    ck_assert_int_eq(mgmt_parse(nul, sizeof(nul), &cmd), MGMT_PARSE_SYNTAX);
    static const char *const unknown[] = {"FOO", "USER FOO x", "HELPER", "HE\tLP", "\xffHELP"};
    for (size_t i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
        ck_assert_int_eq(mgmt_parse(unknown[i], strlen(unknown[i]), &cmd), MGMT_PARSE_UNKNOWN);
    }
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_parse");
    TCase *grammar = tcase_create("grammar");
    tcase_add_test(grammar, protocol_constants_and_every_command_grammar);
    tcase_add_test(grammar, keyword_case_folding_and_password_spaces);
    tcase_add_test(grammar, malformed_lines_and_unknown_commands_are_distinguished);
    suite_add_tcase(suite, grammar);
    return suite;
}
