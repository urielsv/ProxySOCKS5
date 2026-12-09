#include "server/socks5/request.h"
#include "support/test_main.h"

#include <netinet/in.h>
#include <string.h>

static const uint8_t ipv4[] = {5, 1, 0, 1, 192, 0, 2, 1, 0x12, 0x34};
static const uint8_t ipv6[] = {5, 1, 0, 4, 0x20, 1, 0x0d, 0xb8, 0, 0,    0,
                               0, 0, 0, 0, 0,    0, 0,    0,    1, 0x12, 0x34};
static const uint8_t domain[] = {5, 1, 0, 3, 4, 'a', '.', 'b', '.', 0x12, 0x34};
static const uint8_t empty_name[] = {5, 1, 0, 3, 0, 0x12, 0x34};

static void append(buffer *in, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ck_assert(buffer_write(in, data[i]));
    }
}

/* FR-003, FR-004, FR-005, FR-008, FR-011 */
static void check_fragmentation(const uint8_t *wire, size_t len, uint32_t *rng) {
    for (unsigned int run = 0; run < 1002; run++) {
        struct request_parser parser;
        request_parser_init(&parser);
        uint8_t data[263];
        buffer in;
        ck_assert(buffer_init(&in, sizeof(data), data));

        for (size_t offset = 0; offset < len;) {
            *rng = *rng * UINT32_C(1664525) + UINT32_C(1013904223);
            size_t remaining = len - offset;
            size_t chunk = remaining;
            if (run == 1) {
                chunk = 1;
            } else if (run > 1) {
                chunk = 1 + ((*rng >> 16) % remaining);
            }
            append(&in, wire + offset, chunk);
            offset += chunk;
            if (offset == len) {
                ck_assert(buffer_write(&in, 0xa5));
            }
            enum request_state state = request_consume(&parser, &in);
            ck_assert_int_eq(request_is_done(state), offset == len);
        }

        const size_t start = wire[3] == REQUEST_ATYP_DOMAIN ? 5 : 4;
        ck_assert_int_eq(parser.state, REQUEST_DONE);
        ck_assert_uint_eq(parser.cmd, wire[1]);
        ck_assert_uint_eq(parser.dest.atyp, wire[3]);
        ck_assert_uint_eq(parser.dest.len, len - start - 2);
        ck_assert_uint_eq(parser.dest.port, 0x1234);
        ck_assert_int_eq(memcmp(parser.dest.addr, wire + start, parser.dest.len), 0);
        uint8_t trailing;
        ck_assert(buffer_read(&in, &trailing));
        ck_assert_uint_eq(trailing, 0xa5);
        ck_assert(!buffer_can_read(&in));
    }
}

START_TEST(complete_requests_preserve_the_following_byte) {
    uint32_t rng = 1;
    check_fragmentation(ipv4, sizeof(ipv4), &rng);
    check_fragmentation(ipv6, sizeof(ipv6), &rng);
    check_fragmentation(domain, sizeof(domain), &rng);
    check_fragmentation(empty_name, sizeof(empty_name), &rng);
    uint8_t longest[262] = {5, 0xff, 0, 3, 255};
    memset(longest + 5, 'x', 255);
    longest[260] = 0x12;
    longest[261] = 0x34;
    check_fragmentation(longest, sizeof(longest), &rng);
}
END_TEST

static void check_consumption(uint8_t *wire, size_t len) {
    size_t end = 0;
    enum request_state terminal = REQUEST_DONE;
    if (len >= 1 && wire[0] != 5) {
        end = 1;
        terminal = REQUEST_ERROR_VERSION;
    } else if (len >= 3 && wire[2] != 0) {
        end = 3;
        terminal = REQUEST_ERROR_RSV;
    } else if (len >= 4) {
        switch (wire[3]) {
        case REQUEST_ATYP_IPV4:
            end = 10;
            break;
        case REQUEST_ATYP_IPV6:
            end = 22;
            break;
        case REQUEST_ATYP_DOMAIN:
            if (len >= 5) {
                end = 7 + wire[4];
            }
            break;
        default:
            end = 4;
            terminal = REQUEST_ERROR_ATYP;
            break;
        }
    }

    struct request_parser parser;
    request_parser_init(&parser);
    buffer in;
    ck_assert(buffer_init(&in, len == 0 ? 1 : len, wire));
    ck_assert(buffer_write_adv(&in, len));
    enum request_state state = request_consume(&parser, &in);
    bool complete = end != 0 && end <= len;
    size_t left = complete ? len - end : 0;
    ck_assert_int_eq(request_is_done(state), complete);
    if (complete) {
        ck_assert_int_eq(state, terminal);
        if (state == REQUEST_DONE) {
            ck_assert_uint_eq(parser.cmd, wire[1]);
        } else {
            enum socks5_reply reply = terminal == REQUEST_ERROR_ATYP
                                          ? SOCKS5_REPLY_ATYP_NOT_SUPPORTED
                                          : SOCKS5_REPLY_GENERAL_FAILURE;
            ck_assert_int_eq(request_error_reply(state), reply);
        }
        ck_assert_int_eq(request_consume(&parser, &in), state);
    } else {
        ck_assert_int_eq(request_error_reply(state), SOCKS5_REPLY_GENERAL_FAILURE);
    }
    size_t remaining;
    buffer_read_ptr(&in, &remaining);
    ck_assert_uint_eq(remaining, left);
}

static void check_all_bytes(const uint8_t *frame, size_t len) {
    uint8_t wire[sizeof(ipv6)];
    for (size_t at = 0; at < len; at++) {
        memcpy(wire, frame, len);
        for (unsigned int byte = 0; byte <= UINT8_MAX; byte++) {
            wire[at] = (uint8_t)byte;
            check_consumption(wire, len);
        }
    }
    memcpy(wire, frame, len);
    for (size_t prefix = 0; prefix < len; prefix++) {
        check_consumption(wire, prefix);
    }
}

/* FR-007, FR-008, FR-011, NFR-013 */
START_TEST(all_bytes_and_truncated_frames) {
    check_all_bytes(ipv4, sizeof(ipv4));
    check_all_bytes(ipv6, sizeof(ipv6));
    check_all_bytes(domain, sizeof(domain));
}
END_TEST

/* FR-011, NFR-013 */
START_TEST(random_input_stops_before_trailing_data_or_reports_incomplete) {
    uint32_t rng = 7;
    uint8_t wire[263];
    for (size_t trial = 0; trial < 100000; trial++) {
        rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
        size_t len = rng % (sizeof(wire) + 1);
        for (size_t i = 0; i < len; i++) {
            rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
            wire[i] = (uint8_t)(rng >> 24);
        }
        if (trial % 2 == 0 && len >= 4) {
            memcpy(wire, domain, 4);
        }
        check_consumption(wire, len);
    }
}
END_TEST

/* FR-007, FR-015 */
START_TEST(reply_bytes_and_unchanged_full_buffer) {
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons(0x1234)};
    const uint8_t address[] = {192, 0, 2, 1};
    memcpy(&v4.sin_addr, address, sizeof(address));
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons(0x1234)};
    memcpy(&v6.sin6_addr, ipv6 + 4, 16);
    struct sockaddr_in6 mapped = {.sin6_family = AF_INET6, .sin6_port = htons(0x1234)};
    mapped.sin6_addr.s6_addr[10] = 0xff;
    mapped.sin6_addr.s6_addr[11] = 0xff;
    memcpy(mapped.sin6_addr.s6_addr + 12, address, sizeof(address));

    const uint8_t failure[] = {5, 7, 0, 1, 0, 0, 0, 0, 0, 0};
    const struct sockaddr *bounds[] = {
        NULL,
        (const struct sockaddr *)&v4,
        (const struct sockaddr *)&v6,
        (const struct sockaddr *)&mapped,
    };
    const uint8_t *expected[] = {failure, ipv4, ipv6, ipv4};

    for (size_t i = 0; i < 4; i++) {
        uint8_t data[22];
        buffer out;
        ck_assert(buffer_init(&out, sizeof(data), data));
        enum socks5_reply reply =
            i == 0 ? SOCKS5_REPLY_COMMAND_NOT_SUPPORTED : SOCKS5_REPLY_SUCCEEDED;
        ck_assert(request_marshal_reply(&out, reply, bounds[i]));
        size_t n;
        const uint8_t *bytes = buffer_read_ptr(&out, &n);
        ck_assert_uint_eq(n, i == 2 ? 22 : 10);
        ck_assert_uint_eq(bytes[1], reply);
        ck_assert_int_eq(memcmp(bytes + 2, expected[i] + 2, n - 2), 0);
        ck_assert_uint_eq(bytes[0], 5);
    }
    uint8_t short_storage[10] = {0};
    buffer short_out;
    ck_assert(buffer_init(&short_out, sizeof(short_storage), short_storage));
    ck_assert(buffer_write(&short_out, 0xa5));
    ck_assert(!request_marshal_reply(&short_out, SOCKS5_REPLY_SUCCEEDED, bounds[1]));
    size_t length;
    buffer_read_ptr(&short_out, &length);
    ck_assert_uint_eq(length, 1);
    ck_assert_uint_eq(short_storage[0], 0xa5);
    ck_assert_uint_eq(short_storage[1], 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("request");
    TCase *protocol = tcase_create("protocol");
    tcase_add_test(protocol, complete_requests_preserve_the_following_byte);
    tcase_add_test(protocol, all_bytes_and_truncated_frames);
    tcase_add_test(protocol, random_input_stops_before_trailing_data_or_reports_incomplete);
    tcase_add_test(protocol, reply_bytes_and_unchanged_full_buffer);
    suite_add_tcase(suite, protocol);
    return suite;
}
