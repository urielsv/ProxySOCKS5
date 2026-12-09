#include "server/mgmt/mgmt_commands.h"

#include "server/access/accesslog.h"
#include "support/test_main.h"

#include <string.h>

static struct mgmt_reply execute_log(const char *text, struct accesslog *log) {
    struct mgmt_command cmd;
    struct mgmt_peer peer = {.authenticated = true};
    struct mgmt_ctx context = {.accesslog = log};
    struct mgmt_reply reply;
    ck_assert_int_eq(mgmt_parse(text, strlen(text), &cmd), MGMT_PARSE_OK);
    mgmt_execute(&cmd, &peer, &context, &reply);
    return reply;
}

static void append_record(struct accesslog *log, const char *user) {
    struct access_record record = {
        .started = 1,
        .username = (const uint8_t *)user,
        .username_len = strlen(user),
        .outcome = ACCESS_OUTCOME_AUTH_FAIL,
    };
    accesslog_append(log, &record);
}

/* FR-043, NFR-003 */
START_TEST(streams_a_snapshot_and_skips_overwritten_records) {
    struct accesslog *log = accesslog_new(3, NULL);
    ck_assert_ptr_nonnull(log);
    append_record(log, "first");
    append_record(log, "overwritten");
    append_record(log, "third");

    struct mgmt_ctx ctx = {.accesslog = log};
    struct mgmt_reply reply = execute_log("LOG 1000", log);
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_int_eq(reply.body, MGMT_BODY_LOG);
    ck_assert_str_eq(reply.text, "3 records");

    size_t len;
    char out[S5MP_REPLY_TEXT_MAX + 1];
    ck_assert(mgmt_reply_next(&reply, &ctx, out, sizeof(out), &len));
    ck_assert_ptr_nonnull(strstr(out, "first"));
    ck_assert_uint_eq(len, strlen(out));
    ck_assert_int_ne(out[len - 1], '\n');

    append_record(log, "newest");
    append_record(log, "also-new");
    ck_assert(mgmt_reply_next(&reply, &ctx, out, sizeof(out), &len));
    ck_assert_ptr_nonnull(strstr(out, "third"));
    ck_assert(!mgmt_reply_next(&reply, &ctx, out, sizeof(out), &len));
    accesslog_free(log);
}
END_TEST

/* FR-043, NFR-013 */
START_TEST(validates_count_and_handles_an_empty_ring) {
    struct accesslog *log = accesslog_new(25, NULL);
    ck_assert_ptr_nonnull(log);
    const char *invalid[] = {"LOG 0", "LOG 1001", "LOG -1", "LOG +1", "LOG 1x"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        struct mgmt_reply reply = execute_log(invalid[i], log);
        ck_assert_int_eq(reply.code, MGMT_E_INVALID);
        ck_assert_int_eq(reply.body, MGMT_BODY_NONE);
    }

    struct mgmt_reply reply = execute_log("LOG", NULL);
    ck_assert_int_eq(reply.code, MGMT_E_INTERNAL);
    ck_assert_int_eq(reply.body, MGMT_BODY_NONE);

    reply = execute_log("LOG", log);
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "0 records");
    for (unsigned i = 0; i < 25; ++i) {
        append_record(log, "test");
    }
    reply = execute_log("LOG", log);
    ck_assert_str_eq(reply.text, "20 records");
    reply = execute_log("LOG 1", log);
    ck_assert_str_eq(reply.text, "1 records");
    accesslog_free(log);
}
END_TEST

/* FR-043, NFR-003 */
START_TEST(a_full_log_emits_one_thousand_lines) {
    struct accesslog *log = accesslog_new(S5MP_BODY_LINES_MAX, NULL);
    ck_assert_ptr_nonnull(log);
    for (unsigned i = 0; i < S5MP_BODY_LINES_MAX; ++i) {
        append_record(log, "test");
    }
    struct mgmt_reply reply = execute_log("LOG 1000", log);
    struct mgmt_ctx ctx = {.accesslog = log};
    char out[S5MP_REPLY_TEXT_MAX + 1];
    size_t len;
    ck_assert_str_eq(reply.text, "1000 records");
    for (unsigned i = 0; i < S5MP_BODY_LINES_MAX; ++i) {
        ck_assert(mgmt_reply_next(&reply, &ctx, out, sizeof(out), &len));
    }
    ck_assert(!mgmt_reply_next(&reply, &ctx, out, sizeof(out), &len));
    accesslog_free(log);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("management LOG");
    TCase *log = tcase_create("records");
    tcase_add_test(log, streams_a_snapshot_and_skips_overwritten_records);
    tcase_add_test(log, validates_count_and_handles_an_empty_ring);
    tcase_add_test(log, a_full_log_emits_one_thousand_lines);
    suite_add_tcase(suite, log);
    return suite;
}
