#include "server/socks5/hello.h"
#include "support/test_main.h"

#include <string.h>

static uint32_t step(uint32_t seed) {
    return seed * UINT32_C(1664525) + UINT32_C(1013904223);
}

static void check_chunks(const uint8_t *wire, size_t len, bool noauth, bool userpass) {
    uint32_t seed = 42;
    for (unsigned int trial = 0; trial < 1002; trial++) {
        struct hello_parser p;
        hello_parser_init(&p);
        ck_assert(!p.started);
        buffer in;
        uint8_t storage[258];
        ck_assert(buffer_init(&in, sizeof(storage), storage));
        for (size_t offset = 0; offset < len;) {
            seed = step(seed);
            size_t remaining = len - offset;
            size_t chunk = trial == 0 ? remaining : trial == 1 ? 1 : 1 + (seed >> 16) % remaining;
            size_t available;
            uint8_t *write = buffer_write_ptr(&in, &available);
            ck_assert_uint_ge(available, chunk);
            memcpy(write, wire + offset, chunk);
            ck_assert(buffer_write_adv(&in, chunk));
            offset += chunk;
            if (offset == len) {
                ck_assert(buffer_write(&in, 0x7e));
            }
            ck_assert_int_eq(hello_is_done(hello_consume(&p, &in)), offset == len);
        }
        ck_assert(p.started);
        ck_assert_int_eq(p.state, HELLO_DONE);
        ck_assert_int_eq(p.offers_noauth, noauth);
        ck_assert_int_eq(p.offers_userpass, userpass);
        for (int enabled = 0; enabled < 2; enabled++) {
            const uint8_t expected = userpass            ? HELLO_METHOD_USERPASS
                                     : noauth && enabled ? HELLO_METHOD_NOAUTH
                                                         : HELLO_METHOD_NONE;
            ck_assert_uint_eq(hello_select(&p, enabled != 0), expected);
        }
        uint8_t trailing;
        ck_assert(buffer_read(&in, &trailing));
        ck_assert_uint_eq(trailing, 0x7e);
        ck_assert(!buffer_can_read(&in));
    }
}

/* FR-009, FR-011, NFR-003 */
START_TEST(method_selection_and_fragmentation) {
    const uint8_t no_methods[] = {5, 0};
    const uint8_t noauth[] = {5, 1, 0};
    const uint8_t userpass[] = {5, 1, 2};
    const uint8_t unsupported[] = {5, 1, 0xff};
    const uint8_t first_noauth[] = {5, 2, 0, 2};
    const uint8_t first_userpass[] = {5, 2, 2, 0};
    check_chunks(no_methods, sizeof(no_methods), false, false);
    check_chunks(noauth, sizeof(noauth), true, false);
    check_chunks(userpass, sizeof(userpass), false, true);
    check_chunks(unsupported, sizeof(unsupported), false, false);
    check_chunks(first_noauth, sizeof(first_noauth), true, true);
    check_chunks(first_userpass, sizeof(first_userpass), true, true);

    uint8_t maximum[257] = {5, 255};
    memset(maximum + 2, 0xfe, sizeof(maximum) - 2);
    maximum[256] = 2;
    check_chunks(maximum, sizeof(maximum), false, true);
}
END_TEST

/* FR-009, FR-011, NFR-013 */
START_TEST(all_bytes_stop_at_the_first_message_boundary) {
    const uint8_t baseline[] = {5, 2, 0, 2, 0x7e};
    for (size_t pos = 0; pos < sizeof(baseline) - 1; pos++) {
        for (unsigned int byte = 0; byte <= UINT8_MAX; byte++) {
            uint8_t wire[sizeof(baseline)];
            memcpy(wire, baseline, sizeof(wire));
            wire[pos] = (uint8_t)byte;
            buffer in;
            struct hello_parser p;
            hello_parser_init(&p);
            ck_assert(buffer_init(&in, sizeof(wire), wire));
            ck_assert(buffer_write_adv(&in, sizeof(wire)));
            enum hello_state expected;
            size_t left;
            if (wire[0] != 5) {
                expected = HELLO_ERROR;
                left = sizeof(wire) - 1;
            } else if (wire[1] > sizeof(wire) - 2) {
                expected = HELLO_METHODS;
                left = 0;
            } else {
                expected = HELLO_DONE;
                left = sizeof(wire) - 2 - wire[1];
                bool noauth = false, userpass = false;
                for (size_t i = 0; i < wire[1]; i++) {
                    noauth |= wire[2 + i] == 0;
                    userpass |= wire[2 + i] == 2;
                }
                ck_assert_int_eq(hello_consume(&p, &in), HELLO_DONE);
                ck_assert_int_eq(p.offers_noauth, noauth);
                ck_assert_int_eq(p.offers_userpass, userpass);
            }
            ck_assert_int_eq(hello_consume(&p, &in), expected);
            size_t remaining;
            buffer_read_ptr(&in, &remaining);
            ck_assert_uint_eq(remaining, left);
            if (expected != HELLO_DONE) {
                ck_assert_uint_eq(hello_select(&p, true), HELLO_METHOD_NONE);
            }
        }
    }
}
END_TEST

/* FR-011, NFR-013 */
START_TEST(random_greetings_respect_the_available_bytes) {
    uint32_t seed = 9;
    uint8_t wire[258];
    for (unsigned int trial = 0; trial < 100000; trial++) {
        seed = step(seed);
        size_t len = seed % sizeof(wire);
        for (size_t i = 0; i < len; i++) {
            seed = step(seed);
            wire[i] = (uint8_t)(seed >> 24);
        }
        if (trial % 2 == 0 && len != 0) {
            wire[0] = 5;
        }
        buffer in;
        struct hello_parser p;
        hello_parser_init(&p);
        ck_assert(buffer_init(&in, sizeof(wire), wire));
        ck_assert(buffer_write_adv(&in, len));
        enum hello_state state = hello_consume(&p, &in);

        size_t end = 0;
        if (len != 0 && wire[0] != 5) {
            end = 1;
            ck_assert_int_eq(state, HELLO_ERROR);
        } else if (len >= 2 && 2u + wire[1] <= len) {
            end = 2u + wire[1];
            ck_assert_int_eq(state, HELLO_DONE);
        } else {
            ck_assert(!hello_is_done(state));
        }
        ck_assert_int_eq(p.started, len != 0);
        size_t remaining;
        buffer_read_ptr(&in, &remaining);
        ck_assert_uint_eq(remaining, end != 0 ? len - end : 0);
    }
}
END_TEST

/* FR-009, FR-015 */
START_TEST(reply_marshalling_is_atomic) {
    uint8_t data[] = {0xab, 0xcd, 0xef};
    buffer out;
    ck_assert(buffer_init(&out, sizeof(data), data));
    ck_assert(buffer_write(&out, 0xab));
    ck_assert(hello_marshal(&out, HELLO_METHOD_USERPASS));
    size_t len;
    buffer_read_ptr(&out, &len);
    ck_assert_uint_eq(len, 3);
    const uint8_t expected[] = {0xab, 5, 2};
    ck_assert_int_eq(memcmp(data, expected, sizeof(expected)), 0);

    ck_assert(buffer_init(&out, 1, data));
    ck_assert(!hello_marshal(&out, HELLO_METHOD_NONE));
    ck_assert(!buffer_can_read(&out));
    ck_assert_uint_eq(data[0], 0xab);
    ck_assert(buffer_init(&out, sizeof(data), data));
    ck_assert(hello_marshal(&out, HELLO_METHOD_NONE));
    ck_assert_uint_eq(data[0], 5);
    ck_assert_uint_eq(data[1], 0xff);
    buffer_reset(&out);
    ck_assert(hello_marshal(&out, HELLO_METHOD_NOAUTH));
    ck_assert_uint_eq(data[1], 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("hello");
    TCase *parser = tcase_create("method negotiation");
    tcase_add_test(parser, method_selection_and_fragmentation);
    tcase_add_test(parser, all_bytes_stop_at_the_first_message_boundary);
    tcase_add_test(parser, random_greetings_respect_the_available_bytes);
    tcase_add_test(parser, reply_marshalling_is_atomic);
    suite_add_tcase(suite, parser);
    return suite;
}
