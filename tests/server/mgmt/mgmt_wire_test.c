#include "common/buffer.h"
#include "common/version.h"
#include "server/mgmt/mgmt_commands.h"
#include "server/mgmt/mgmt_wire.h"
#include "support/test_main.h"

#include <string.h>

static void init(buffer *out, uint8_t *raw, size_t cap) {
    memset(raw, 0, cap);
    ck_assert(buffer_init(out, cap, raw));
}

static void assert_contents(const buffer *out, const uint8_t *raw, const char *expected) {
    size_t len = 0;
    const uint8_t *got = buffer_read_ptr((buffer *)out, &len);
    ck_assert_uint_eq(len, strlen(expected));
    ck_assert_mem_eq(got, expected, len);
    ck_assert_ptr_eq(got, raw);
}

/* FR-052 */
START_TEST(greeting_names_the_protocol_and_version) {
    uint8_t raw[64];
    buffer out;
    init(&out, raw, sizeof raw);
    ck_assert(mgmt_wire_greeting(&out));
    assert_contents(&out, raw, "+OK S5MP/1 " PROJECT_VERSION " ready\r\n");
}
END_TEST

/* FR-050 */
START_TEST(status_and_body_use_crlf_and_dot_stuffing) {
    uint8_t raw[128];
    buffer out;
    struct mgmt_reply reply = {.code = MGMT_OK, .text = "bye"};
    init(&out, raw, sizeof raw);
    ck_assert(mgmt_wire_status(&out, &reply));
    ck_assert(mgmt_wire_body_line(&out, ".hidden", 7));
    ck_assert(mgmt_wire_body_line(&out, "a\nb", 3));
    ck_assert(mgmt_wire_body_end(&out));
    assert_contents(&out, raw, "+OK bye\r\n..hidden\r\na?b\r\n.\r\n");

    reply = (struct mgmt_reply){.code = MGMT_E_STATE};
    uint8_t err[64];
    buffer bad;
    init(&bad, err, sizeof err);
    ck_assert(mgmt_wire_status(&bad, &reply));
    size_t len = 0;
    const uint8_t *got = buffer_read_ptr(&bad, &len);
    ck_assert_mem_eq(got, "-ERR STATE\r\n", len);
}
END_TEST

/* NFR-003 */
START_TEST(a_1024_byte_body_line_fits) {
    uint8_t raw[1200];
    buffer out;
    char line[1024];
    init(&out, raw, sizeof raw);
    memset(line, 'x', sizeof line);
    ck_assert(mgmt_wire_body_line(&out, line, sizeof line));
    size_t len = 0;
    const uint8_t *got = buffer_read_ptr(&out, &len);
    ck_assert_uint_eq(len, sizeof line + 2);
    ck_assert_mem_eq(got, line, sizeof line);
    ck_assert_mem_eq(got + sizeof line, "\r\n", 2);

    line[0] = '.';
    uint8_t raw_dot[1200];
    buffer stuffed;
    init(&stuffed, raw_dot, sizeof raw_dot);
    ck_assert(!mgmt_wire_body_line(&stuffed, line, sizeof line));
    ck_assert(!buffer_can_read(&stuffed));
}
END_TEST

/* NFR-003 */
START_TEST(a_short_buffer_is_left_unchanged) {
    uint8_t raw[4];
    buffer out;
    init(&out, raw, sizeof raw);
    ck_assert(!mgmt_wire_greeting(&out));
    ck_assert(!buffer_can_read(&out));
    ck_assert_mem_eq(raw, "\0\0\0\0", 4);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_wire");
    TCase *wire = tcase_create("wire");
    tcase_add_test(wire, greeting_names_the_protocol_and_version);
    tcase_add_test(wire, status_and_body_use_crlf_and_dot_stuffing);
    tcase_add_test(wire, a_1024_byte_body_line_fits);
    tcase_add_test(wire, a_short_buffer_is_left_unchanged);
    suite_add_tcase(suite, wire);
    return suite;
}
