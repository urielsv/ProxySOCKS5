#include "server/mgmt/mgmt_commands.h"
#include "server/mgmt/mgmt_parse.h"
#include "support/test_main.h"

#include <string.h>

static struct mgmt_reply execute(const char *line, bool authenticated) {
    struct mgmt_command cmd;
    struct mgmt_peer peer = {.authenticated = authenticated};
    struct mgmt_reply reply;
    ck_assert_int_eq(mgmt_parse(line, strlen(line), &cmd), MGMT_PARSE_OK);
    mgmt_execute(&cmd, &peer, NULL, &reply);
    return reply;
}

/* FR-052 */
START_TEST(unauthenticated_commands_other_than_help_and_quit_are_rejected) {
    struct mgmt_reply reply = execute("METRICS", false);
    ck_assert_int_eq(reply.code, MGMT_E_STATE);
    ck_assert_str_eq(mgmt_code_name(reply.code), "STATE");

    reply = execute("HELP extra", false);
    ck_assert_int_eq(reply.code, MGMT_E_SYNTAX);

    reply = execute("QUIT", false);
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "bye");
    ck_assert(reply.close_after);
}
END_TEST

/* FR-053, BR-011 */
START_TEST(help_lists_every_section_4_command_and_creds_is_unknown) {
    struct mgmt_reply reply = execute("HELP", false);
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_int_eq(reply.body, MGMT_BODY_HELP);
    char line[64];
    size_t len = 0;
    size_t count = 0;
    bool saw_creds = false;
    while (mgmt_reply_next(&reply, NULL, line, sizeof line, &len)) {
        count++;
        if (len >= 5 && memcmp(line, "CREDS", 5) == 0) {
            saw_creds = true;
        }
        ck_assert_uint_eq(len, strlen(line));
    }
    ck_assert_uint_eq(count, 14);
    ck_assert(saw_creds);

    reply = execute("CREDS", true);
    ck_assert_int_eq(reply.code, MGMT_E_UNKNOWN);
    reply = execute("CREDS", false);
    ck_assert_int_eq(reply.code, MGMT_E_STATE);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_commands");
    TCase *commands = tcase_create("commands");
    tcase_add_test(commands, unauthenticated_commands_other_than_help_and_quit_are_rejected);
    tcase_add_test(commands, help_lists_every_section_4_command_and_creds_is_unknown);
    suite_add_tcase(suite, commands);
    return suite;
}
