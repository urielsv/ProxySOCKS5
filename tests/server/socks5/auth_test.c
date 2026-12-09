#include "server/socks5/auth.h"
#include "support/test_main.h"

#include <string.h>

static uint32_t step(uint32_t seed) {
    return seed * UINT32_C(1664525) + UINT32_C(1013904223);
}

static void check_credentials(const struct auth_parser *p, const uint8_t *wire) {
    size_t pass_len_index = 2u + wire[1];
    ck_assert_uint_eq(p->ulen, wire[1]);
    ck_assert_uint_eq(p->plen, wire[pass_len_index]);
    ck_assert_int_eq(memcmp(p->uname, wire + 2, p->ulen), 0);
    ck_assert_int_eq(memcmp(p->passwd, wire + pass_len_index + 1, p->plen), 0);
}

static void check_fragments(const uint8_t *wire, size_t len, size_t capacity) {
    static const uint8_t zero_password[AUTH_FIELD_MAX];
    uint32_t seed = 17;
    for (unsigned int trial = 0; trial < 1002; trial++) {
        struct auth_parser p;
        auth_parser_init(&p);
        uint8_t storage[514];
        buffer in;
        ck_assert(buffer_init(&in, capacity, storage));
        for (size_t offset = 0; offset < len;) {
            seed = step(seed);
            size_t available;
            uint8_t *write = buffer_write_ptr(&in, &available);
            size_t remaining = len - offset;
            size_t chunk = trial == 0 ? remaining : trial == 1 ? 1 : 1 + (seed >> 16) % remaining;
            if (chunk > available) {
                chunk = available;
            } else if (chunk == available && chunk == remaining) {
                chunk--;
            }
            ck_assert_uint_gt(chunk, 0);
            memcpy(write, wire + offset, chunk);
            ck_assert(buffer_write_adv(&in, chunk));
            offset += chunk;
            if (offset == len) {
                ck_assert(buffer_write(&in, 0x05));
            }
            ck_assert_int_eq(auth_is_done(auth_consume(&p, &in)), offset == len);
            size_t password_offset = 3u + wire[1];
            if (offset > password_offset) {
                size_t erased = offset - password_offset;
                if (erased > chunk) {
                    erased = chunk;
                }
                ck_assert_int_eq(memcmp(write + chunk - erased, zero_password, erased), 0);
            }
        }
        ck_assert_int_eq(p.state, AUTH_DONE);
        check_credentials(&p, wire);
        uint8_t trailing;
        ck_assert(buffer_read(&in, &trailing));
        ck_assert_uint_eq(trailing, 0x05);
        ck_assert(!buffer_can_read(&in));
        auth_parser_wipe(&p);
        ck_assert_int_eq(memcmp(p.passwd, zero_password, sizeof(p.passwd)), 0);
        ck_assert_uint_eq(p.plen, 0);
        ck_assert_int_eq(memcmp(p.uname, wire + 2, p.ulen), 0);
    }
}

/* FR-010, FR-011, NFR-003, NFR-011 */
START_TEST(empty_and_maximum_fields_remain_framed) {
    const uint8_t ordinary[] = {1, 3, 'u', 's', 'r', 2, 0, 0xff};
    const uint8_t no_user[] = {1, 0, 2, 'p', 'w'};
    const uint8_t no_password[] = {1, 2, 'm', 'e', 0};
    const uint8_t empty[] = {1, 0, 0};
    check_fragments(ordinary, sizeof(ordinary), 514);
    check_fragments(no_user, sizeof(no_user), 514);
    check_fragments(no_password, sizeof(no_password), 514);
    check_fragments(empty, sizeof(empty), 514);

    uint8_t maximum[513] = {1, 255};
    memset(maximum + 2, 'u', 255);
    maximum[257] = 255;
    memset(maximum + 258, 0xfe, 255);
    check_fragments(maximum, sizeof(maximum), 514);
    check_fragments(maximum, sizeof(maximum), 512);
}
END_TEST

static void check_consumption(const uint8_t *wire, size_t len) {
    uint8_t storage[514];
    ck_assert_uint_le(len, sizeof(storage));
    memcpy(storage, wire, len);
    struct auth_parser p;
    auth_parser_init(&p);
    buffer in;
    ck_assert(buffer_init(&in, len != 0 ? len : 1, storage));
    ck_assert(buffer_write_adv(&in, len));
    enum auth_state state = auth_consume(&p, &in);
    size_t end = 0;
    if (len > 0 && wire[0] != 1) {
        end = 1;
        ck_assert_int_eq(state, AUTH_ERROR);
    } else {
        if (len >= 3 && len >= 3u + wire[1]) {
            size_t total = 3u + wire[1] + wire[2u + wire[1]];
            if (len >= total) {
                end = total;
                ck_assert_int_eq(state, AUTH_DONE);
                check_credentials(&p, wire);
            }
        }
        if (end == 0) {
            ck_assert(!auth_is_done(state));
        }
    }
    if (end != 0) {
        ck_assert_int_eq(auth_consume(&p, &in), state);
    }
    size_t remaining;
    buffer_read_ptr(&in, &remaining);
    ck_assert_uint_eq(remaining, end != 0 ? len - end : 0);
    if (remaining != 0) {
        ck_assert_int_eq(memcmp(storage + end, wire + end, remaining), 0);
    }
    auth_parser_wipe(&p);
}

/* FR-010, FR-011, NFR-013 */
START_TEST(all_bytes_and_truncated_credentials) {
    const uint8_t baseline[] = {1, 2, 'a', 'b', 3, 'x', 'y', 'z', 5};
    uint8_t wire[sizeof(baseline)];
    for (size_t pos = 0; pos < sizeof(baseline) - 1; pos++) {
        memcpy(wire, baseline, sizeof(wire));
        for (unsigned int byte = 0; byte <= UINT8_MAX; byte++) {
            wire[pos] = (uint8_t)byte;
            check_consumption(wire, sizeof(wire));
        }
    }
    memcpy(wire, baseline, sizeof(wire));
    for (size_t prefix = 0; prefix < sizeof(baseline); prefix++) {
        check_consumption(wire, prefix);
    }
}
END_TEST

/* FR-011, NFR-013 */
START_TEST(random_auth_messages_respect_the_available_bytes) {
    uint32_t seed = 13;
    uint8_t wire[514];
    for (unsigned int trial = 0; trial < 100000; trial++) {
        seed = step(seed);
        size_t len = seed % sizeof(wire);
        for (size_t i = 0; i < len; i++) {
            seed = step(seed);
            wire[i] = (uint8_t)(seed >> 24);
        }
        if (trial % 2 == 0 && len != 0) {
            wire[0] = 1;
        }
        check_consumption(wire, len);
    }
}
END_TEST

/* NFR-011, FR-011 */
START_TEST(wiping_partial_password_stops_the_in_progress_frame) {
    const uint8_t prefix[] = {1, 1, 'u', 2, 'p'};
    struct auth_parser p;
    auth_parser_init(&p);
    for (size_t i = 0; i < sizeof(prefix); i++) {
        ck_assert(!auth_is_done(auth_parser_feed(&p, prefix[i])));
    }
    auth_parser_wipe(&p);
    ck_assert_uint_eq(p.plen, 0);
    ck_assert_uint_eq(p.passwd[0], 0);
    ck_assert_int_eq(auth_parser_feed(&p, 'w'), AUTH_ERROR);
}
END_TEST

/* FR-010, FR-015 */
START_TEST(reply_marshalling_is_atomic_and_uses_version_one) {
    uint8_t data[] = {0xaa, 0xbb, 0xcc};
    buffer out;
    ck_assert(buffer_init(&out, sizeof(data), data));
    ck_assert(buffer_write(&out, 0xaa));
    ck_assert(auth_marshal(&out, AUTH_STATUS_FAIL));
    size_t len;
    buffer_read_ptr(&out, &len);
    ck_assert_uint_eq(len, 3);
    const uint8_t expected[] = {0xaa, 1, 1};
    ck_assert_int_eq(memcmp(data, expected, sizeof(expected)), 0);

    ck_assert(buffer_init(&out, 1, data));
    ck_assert(!auth_marshal(&out, AUTH_STATUS_OK));
    ck_assert(!buffer_can_read(&out));
    ck_assert_uint_eq(data[0], 0xaa);
    ck_assert(buffer_init(&out, 2, data));
    ck_assert(auth_marshal(&out, AUTH_STATUS_OK));
    ck_assert_uint_eq(data[0], 1);
    ck_assert_uint_eq(data[1], 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("auth");
    TCase *parser = tcase_create("authentication");
    tcase_set_timeout(parser, 20);
    tcase_add_test(parser, empty_and_maximum_fields_remain_framed);
    tcase_add_test(parser, all_bytes_and_truncated_credentials);
    tcase_add_test(parser, random_auth_messages_respect_the_available_bytes);
    tcase_add_test(parser, wiping_partial_password_stops_the_in_progress_frame);
    tcase_add_test(parser, reply_marshalling_is_atomic_and_uses_version_one);
    suite_add_tcase(suite, parser);
    return suite;
}
