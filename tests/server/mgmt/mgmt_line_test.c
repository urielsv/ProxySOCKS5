#include "server/mgmt/mgmt_line.h"
#include "support/test_main.h"

#include <string.h>

struct expectation {
    enum mgmt_line_event event;
    size_t length;
    const char *bytes;
};

static void check_chunks(const char *wire, size_t len, const struct expectation *expected,
                         size_t events) {
    for (uint32_t trial = 0; trial < 34; trial++) {
        struct mgmt_line framer;
        mgmt_line_init(&framer);
        uint32_t rng = trial;
        size_t seen = 0;
        for (size_t offset = 0; offset < len;) {
            uint8_t storage[3 * S5MP_LINE_MAX];
            size_t chunk = len - offset;
            if (trial == 1) {
                chunk = 1;
            } else if (trial > 1) {
                rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
                size_t proposed = 1 + (rng >> 24);
                if (proposed < chunk) {
                    chunk = proposed;
                }
            }
            buffer in;
            ck_assert(buffer_init(&in, sizeof(storage), storage));
            memcpy(storage, wire + offset, chunk);
            ck_assert(buffer_write_adv(&in, chunk));
            offset += chunk;
            while (buffer_can_read(&in)) {
                enum mgmt_line_event event = mgmt_line_feed(&framer, &in);
                if (event == MGMT_LINE_NEED_MORE) {
                    ck_assert(!buffer_can_read(&in));
                    break;
                }
                ck_assert_msg(seen < events, "Unexpected event at trial %u", trial);
                ck_assert_msg(event == expected[seen].event, "Wrong event at trial %u", trial);
                if (event == MGMT_LINE_READY) {
                    size_t size;
                    const char *line = mgmt_line_text(&framer, &size);
                    ck_assert_uint_eq(size, expected[seen].length);
                    if (size != 0) {
                        ck_assert_int_eq(memcmp(line, expected[seen].bytes, size), 0);
                    }
                    mgmt_line_wipe(&framer);
                    for (size_t i = 0; i < sizeof(framer.data); i++) {
                        ck_assert_int_eq(framer.data[i], 0);
                    }
                }
                seen++;
            }
        }
        ck_assert_msg(seen == events, "Wrong event count at trial %u", trial);
    }
}

/* NFR-003, NFR-013, NFR-011 */
START_TEST(split_terminators_and_buffered_following_lines) {
    const char wire[] = "HELP\r\nQUIT\n\r\nA\rB\0\n";
    const struct expectation expected[] = {
        {MGMT_LINE_READY, 4, "HELP"},
        {MGMT_LINE_READY, 4, "QUIT"},
        {MGMT_LINE_READY, 0, NULL},
        {MGMT_LINE_READY, 4, "A\rB\0"},
    };
    check_chunks(wire, sizeof(wire) - 1, expected, sizeof(expected) / sizeof(expected[0]));
}
END_TEST

/* NFR-003, NFR-013 */
START_TEST(line_limit_and_discard_recovery) {
    char wire[1100];
    memset(wire, 'x', sizeof(wire));
    const struct expectation valid_crlf[] = {{MGMT_LINE_READY, 510, wire}};
    wire[510] = '\r';
    wire[511] = '\n';
    check_chunks(wire, 512, valid_crlf, 1);
    const struct expectation valid_lf[] = {{MGMT_LINE_READY, 511, wire}};
    wire[510] = 'x';
    check_chunks(wire, 512, valid_lf, 1);

    const struct expectation overflow[] = {{MGMT_LINE_TOO_LONG, 0, NULL}};
    wire[511] = '\r';
    wire[512] = '\n';
    check_chunks(wire, 513, overflow, 1);
    wire[511] = 'x';
    check_chunks(wire, 513, overflow, 1);
    wire[512] = 'x';
    check_chunks(wire, sizeof(wire), overflow, 1);

    memcpy(wire + 1094, "\nHELP\n", 6);
    const struct expectation recovered[] = {
        {MGMT_LINE_TOO_LONG, 0, NULL},
        {MGMT_LINE_READY, 4, "HELP"},
    };
    check_chunks(wire, sizeof(wire), recovered, 2);

    const size_t login_len = 6 + 255 + 1 + 255 + 1;
    memcpy(wire, "LOGIN ", 6);
    memset(wire + 6, 'u', 255);
    wire[6 + 255] = ' ';
    memset(wire + 6 + 255 + 1, 'p', 255);
    wire[login_len - 1] = '\n';
    check_chunks(wire, login_len, overflow, 1);
}
END_TEST

/* NFR-003 */
START_TEST(next_feed_releases_ready_line_without_a_wipe_call) {
    uint8_t storage[] = "HELP\nGET";
    buffer in;
    struct mgmt_line framer;
    ck_assert(buffer_init(&in, sizeof(storage), storage));
    ck_assert(buffer_write_adv(&in, sizeof(storage) - 1));
    mgmt_line_init(&framer);
    ck_assert_int_eq(mgmt_line_feed(&framer, &in), MGMT_LINE_READY);
    size_t len;
    const char *line = mgmt_line_text(&framer, &len);
    ck_assert_uint_eq(len, 4);
    ck_assert_int_eq(memcmp(line, "HELP", len), 0);
    ck_assert_int_eq(mgmt_line_feed(&framer, &in), MGMT_LINE_NEED_MORE);
    ck_assert(buffer_write(&in, '\n'));
    ck_assert_int_eq(mgmt_line_feed(&framer, &in), MGMT_LINE_READY);
    line = mgmt_line_text(&framer, &len);
    ck_assert_uint_eq(len, 3);
    ck_assert_int_eq(memcmp(line, "GET", len), 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_line");
    TCase *framing = tcase_create("framing");
    tcase_add_test(framing, split_terminators_and_buffered_following_lines);
    tcase_add_test(framing, line_limit_and_discard_recovery);
    tcase_add_test(framing, next_feed_releases_ready_line_without_a_wipe_call);
    suite_add_tcase(suite, framing);
    return suite;
}
