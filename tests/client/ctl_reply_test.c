#include "client/ctl_reply.h"
#include "support/test_main.h"

#include <string.h>

static void parse_transcript(const char *wire, bool multiline, const char *const *expected,
                             const enum ctl_reply_event *events, size_t count) {
    for (int split = 0; split < 2; split++) {
        uint8_t storage[4096];
        buffer in;
        ck_assert(buffer_init(&in, sizeof(storage), storage));
        struct ctl_reply parser;
        ctl_reply_start(&parser, multiline);
        size_t at = 0;
        size_t len = strlen(wire);
        for (size_t i = 0; i < len;) {
            size_t chunk = split ? 1 : len;
            memcpy(storage, wire + i, chunk);
            ck_assert(buffer_write_adv(&in, chunk));
            i += chunk;
            for (;;) {
                const char *text;
                size_t n;
                enum ctl_reply_event event = ctl_reply_feed(&parser, &in, &text, &n);
                if (event == CTL_REPLY_NEED_MORE) {
                    break;
                }
                ck_assert_uint_lt(at, count);
                ck_assert_int_eq(event, events[at]);
                if (event != CTL_REPLY_END) {
                    ck_assert_uint_eq(n, strlen(expected[at]));
                    ck_assert_int_eq(memcmp(text, expected[at], n), 0);
                }
                at++;
                if (event == CTL_REPLY_END) {
                    break;
                }
            }
        }
        ck_assert_uint_eq(at, count);
    }
}

/* FR-053, NFR-003 */
START_TEST(status_body_and_dot_unstuffing) {
    const char *single[] = {"value", NULL};
    enum ctl_reply_event single_events[] = {CTL_REPLY_STATUS, CTL_REPLY_END};
    parse_transcript("+OK value\r\n", false, single, single_events, 2);
    const char *failure[] = {"AUTH denied", NULL};
    parse_transcript("-ERR AUTH denied\n", true, failure, single_events, 2);
    const char *body[] = {"", ".first", "..second", "", NULL};
    enum ctl_reply_event body_events[] = {CTL_REPLY_STATUS, CTL_REPLY_LINE, CTL_REPLY_LINE,
                                          CTL_REPLY_LINE, CTL_REPLY_END};
    parse_transcript("+OK\n..first\r\n...second\n\n.\r\n", true, body, body_events, 5);
}
END_TEST

/* FR-053, NFR-013 */
START_TEST(malformed_and_overlong_lines_are_errors) {
    static const char *const bad[] = {"OK\r\n", "+OKAY\r\n", "-ERR\r\n", "+OK a\rb\n",
                                      "+OK\n.bad\n"};
    uint8_t data[1100];
    buffer in;
    struct ctl_reply parser;
    const char *text;
    size_t len;
    if (_i < 5) {
        len = strlen(bad[_i]);
        memcpy(data, bad[_i], len);
    } else {
        memset(data, 'x', sizeof(data));
        memcpy(data, "+OK ", 4);
        len = sizeof(data);
    }
    ck_assert(buffer_init(&in, sizeof(data), data));
    ck_assert(buffer_write_adv(&in, len));
    ctl_reply_start(&parser, true);
    enum ctl_reply_event event;
    do {
        event = ctl_reply_feed(&parser, &in, &text, &len);
    } while (event == CTL_REPLY_STATUS || event == CTL_REPLY_LINE);
    ck_assert_int_eq(event, CTL_REPLY_ERROR);
}
END_TEST

/* FR-053, NFR-003 */
START_TEST(maximum_line_and_following_reply) {
    uint8_t data[1035];
    memcpy(data, "+OK ", 4);
    memset(data + 4, 'x', 1020);
    memcpy(data + 1024, "\r\n+OK\r\n", 7);
    buffer in;
    struct ctl_reply parser;
    const char *text;
    size_t len;
    ck_assert(buffer_init(&in, sizeof(data), data));
    ck_assert(buffer_write_adv(&in, 1031));
    ctl_reply_start(&parser, false);
    ck_assert_int_eq(ctl_reply_feed(&parser, &in, &text, &len), CTL_REPLY_STATUS);
    ck_assert_uint_eq(len, 1020);
    ck_assert_int_eq(ctl_reply_feed(&parser, &in, &text, &len), CTL_REPLY_END);
    ctl_reply_start(&parser, false);
    ck_assert_int_eq(ctl_reply_feed(&parser, &in, &text, &len), CTL_REPLY_STATUS);
    ck_assert_uint_eq(len, 0);
}
END_TEST

/* NFR-003, NFR-013: reject NUL and bound an unterminated multiline reply. */
START_TEST(nul_and_excess_body_lines) {
    uint8_t data[16];
    buffer in;
    struct ctl_reply parser;
    const char *text;
    size_t len;
    ck_assert(buffer_init(&in, sizeof(data), data));
    memcpy(data, "+OK \0\n", 6);
    ck_assert(buffer_write_adv(&in, 6));
    ctl_reply_start(&parser, false);
    ck_assert_int_eq(ctl_reply_feed(&parser, &in, &text, &len), CTL_REPLY_ERROR);
    ck_assert_int_eq(ctl_reply_feed(&parser, &in, &text, &len), CTL_REPLY_ERROR);
    buffer_reset(&in);
    memcpy(data, "+OK\n", 4);
    ck_assert(buffer_write_adv(&in, 4));
    ctl_reply_start(&parser, true);
    ck_assert_int_eq(ctl_reply_feed(&parser, &in, &text, &len), CTL_REPLY_STATUS);
    for (int i = 0; i <= S5MP_BODY_LINES_MAX; i++) {
        memcpy(data, "x\n", 2);
        ck_assert(buffer_write_adv(&in, 2));
        ck_assert_int_eq(ctl_reply_feed(&parser, &in, &text, &len),
                         i < S5MP_BODY_LINES_MAX ? CTL_REPLY_LINE : CTL_REPLY_ERROR);
    }
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("ctl_reply");
    TCase *wire = tcase_create("wire");
    tcase_add_test(wire, status_body_and_dot_unstuffing);
    tcase_add_loop_test(wire, malformed_and_overlong_lines_are_errors, 0, 6);
    tcase_add_test(wire, maximum_line_and_following_reply);
    tcase_add_test(wire, nul_and_excess_body_lines);
    suite_add_tcase(suite, wire);
    return suite;
}
