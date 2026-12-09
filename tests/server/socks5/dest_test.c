#include "common/netutil.h"
#include "server/socks5/dest.h"
#include "support/test_main.h"

#include <string.h>

static struct request_dest domain(const char *name, uint16_t port) {
    struct request_dest in = {.atyp = REQUEST_ATYP_DOMAIN, .port = port};
    size_t len = strlen(name);
    ck_assert_uint_le(len, sizeof(in.addr));
    in.len = (uint8_t)len;
    memcpy(in.addr, name, len);
    return in;
}

static struct sockaddr_storage address(const char *text, uint16_t port) {
    struct sockaddr_storage a;
    socklen_t len;
    ck_assert(netutil_parse_ip(text, port, &a, &len));
    return a;
}

/* FR-005, FR-016, NFR-013 */
START_TEST(names_accept_only_visible_ascii_and_keep_the_trailing_dot) {
    struct dest_target out;
    struct request_dest in = domain("example.test.", 443);
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert(out.is_name);
    ck_assert_str_eq(out.name, "example.test.");
    ck_assert_uint_eq(out.port, 443);

    in = domain("abc", 443);
    for (size_t at = 0; at < in.len; at++) {
        uint8_t original = in.addr[at];
        for (unsigned int byte = 0; byte <= UINT8_MAX; byte++) {
            in.addr[at] = (uint8_t)byte;
            enum dest_verdict expected = byte > 0x20 && byte < 0x7f ? DEST_OK : DEST_INVALID;
            ck_assert_int_eq(dest_from_request(&in, &out), expected);
        }
        in.addr[at] = original;
    }

    const char *invalid[] = {"", ".", "0.0.0.0", "::", "::ffff:0.0.0.0"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        in = domain(invalid[i], 443);
        ck_assert_int_eq(dest_from_request(&in, &out), DEST_INVALID);
    }
    in = domain("example.test", 0);
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_INVALID);

    in = domain("fe80::1%en0", 443);
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert(out.is_name);
    ck_assert_str_eq(out.name, "fe80::1%en0");

    in.len = 255;
    memset(in.addr, 'x', sizeof(in.addr));
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert(out.is_name);
    ck_assert_uint_eq(strlen(out.name), 255);
}
END_TEST

/* FR-003, FR-004, FR-016 */
START_TEST(literals_and_wire_addresses_preserve_ports_and_normalize_mapped_ipv4) {
    struct dest_target out;
    struct request_dest in = domain("::ffff:192.0.2.1", 443);
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert(!out.is_name);
    ck_assert_int_eq(out.addr.ss_family, AF_INET);
    ck_assert_uint_eq(out.addr_len, sizeof(struct sockaddr_in));
    const struct sockaddr_in *v4 = (const struct sockaddr_in *)&out.addr;
    ck_assert_uint_eq(ntohs(v4->sin_port), 443);
    ck_assert_uint_eq(ntohl(v4->sin_addr.s_addr), 0xc0000201u);

    in = domain("192.0.2.1", 443);
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert_int_eq(out.addr.ss_family, AF_INET);

    in = domain("2001:db8::1", 443);
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert(!out.is_name);
    ck_assert_int_eq(out.addr.ss_family, AF_INET6);
    ck_assert_uint_eq(out.addr_len, sizeof(struct sockaddr_in6));
    const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)&out.addr;
    ck_assert_uint_eq(ntohs(v6->sin6_port), 443);

    in = (struct request_dest){
        .atyp = REQUEST_ATYP_IPV4, .len = 4, .port = 443, .addr = {192, 0, 2, 1}};
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert_uint_eq(ntohl(v4->sin_addr.s_addr), 0xc0000201u);
    memset(in.addr, 0, sizeof(in.addr));
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_INVALID);
    in.atyp = REQUEST_ATYP_IPV6;
    in.len = 16;
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_INVALID);
    in.addr[10] = in.addr[11] = 0xff;
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_INVALID);
    in.addr[12] = 192;
    in.addr[14] = 2;
    in.addr[15] = 1;
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert_int_eq(out.addr.ss_family, AF_INET);
    ck_assert_uint_eq(ntohl(v4->sin_addr.s_addr), 0xc0000201u);

    const uint8_t native_ipv6[] = {0x20, 1, 0x0d, 0xb8, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    memcpy(in.addr, native_ipv6, sizeof(native_ipv6));
    ck_assert_int_eq(dest_from_request(&in, &out), DEST_OK);
    ck_assert_int_eq(out.addr.ss_family, AF_INET6);
    ck_assert_uint_eq(out.addr_len, sizeof(struct sockaddr_in6));
    ck_assert_uint_eq(ntohs(v6->sin6_port), 443);
    ck_assert_int_eq(memcmp(&v6->sin6_addr, native_ipv6, sizeof(native_ipv6)), 0);

    struct sockaddr_storage mapped = address("::ffff:192.0.2.1", 5555);
    socklen_t len = sizeof(struct sockaddr_in6);
    dest_normalize(&mapped, &len);
    ck_assert_int_eq(mapped.ss_family, AF_INET);
    ck_assert_uint_eq(len, sizeof(struct sockaddr_in));
    ck_assert_uint_eq(ntohs(((const struct sockaddr_in *)&mapped)->sin_port), 5555);
}
END_TEST

/* FR-013, FR-016 */
START_TEST(attempt_policy_covers_loopback_and_listener_endpoints) {
    struct dest_listeners listeners = {
        .items = {{.addr = address("192.0.2.1", 1080), .len = sizeof(struct sockaddr_in)},
                  {.addr = address("::", 1081),
                   .len = sizeof(struct sockaddr_in6),
                   .wildcard = true}},
        .n = 2,
    };
    const struct {
        const char *name;
        uint16_t port;
        enum dest_verdict disabled;
        enum dest_verdict enabled;
    } cases[] = {
        {"0.0.0.0", 1080, DEST_INVALID, DEST_INVALID},
        {"::", 1080, DEST_INVALID, DEST_INVALID},
        {"::ffff:0.0.0.0", 1080, DEST_INVALID, DEST_INVALID},
        {"127.0.0.0", 1080, DEST_DENIED, DEST_OK},
        {"127.255.255.255", 1080, DEST_DENIED, DEST_OK},
        {"126.255.255.255", 1080, DEST_OK, DEST_OK},
        {"128.0.0.0", 1080, DEST_OK, DEST_OK},
        {"::1", 1080, DEST_DENIED, DEST_OK},
        {"::2", 1080, DEST_OK, DEST_OK},
        {"::ffff:127.2.3.4", 1080, DEST_DENIED, DEST_OK},
        {"::ffff:128.0.0.1", 1080, DEST_OK, DEST_OK},
        {"192.0.2.1", 1080, DEST_DENIED, DEST_OK},
        {"::ffff:192.0.2.1", 1080, DEST_DENIED, DEST_OK},
        {"192.0.2.1", 1081, DEST_OK, DEST_OK},
        {"192.0.2.2", 1080, DEST_OK, DEST_OK},
        {"2001:db8::1", 1081, DEST_OK, DEST_OK},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct sockaddr_storage a = address(cases[i].name, cases[i].port);
        const struct sockaddr *sa = (const struct sockaddr *)&a;
        ck_assert_int_eq(dest_check_address(sa, &listeners, false), cases[i].disabled);
        ck_assert_int_eq(dest_check_address(sa, &listeners, true), cases[i].enabled);
    }
}
END_TEST

/* FR-013 */
START_TEST(self_connection_requires_matching_addresses_and_a_listener_port) {
    struct dest_listeners listeners = {
        .items = {{.addr = address("::", 1080),
                   .len = sizeof(struct sockaddr_in6),
                   .wildcard = true}},
        .n = 1,
    };
    struct sockaddr_storage local = address("192.0.2.1", 40000);
    struct sockaddr_storage same = address("::ffff:192.0.2.1", 1080);
    struct sockaddr_storage wrong_port = address("192.0.2.1", 1081);
    struct sockaddr_storage wrong_address = address("192.0.2.2", 1080);
    const struct sockaddr *sa = (const struct sockaddr *)&local;
    ck_assert(dest_is_self(sa, (const struct sockaddr *)&same, &listeners));
    ck_assert(!dest_is_self(sa, (const struct sockaddr *)&wrong_port, &listeners));
    ck_assert(!dest_is_self(sa, (const struct sockaddr *)&wrong_address, &listeners));

    local = address("2001:db8::1", 40000);
    same = address("2001:db8::1", 1080);
    ck_assert(dest_is_self(sa, (const struct sockaddr *)&same, &listeners));
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("dest");
    TCase *rules = tcase_create("rules");
    tcase_add_test(rules, names_accept_only_visible_ascii_and_keep_the_trailing_dot);
    tcase_add_test(rules, literals_and_wire_addresses_preserve_ports_and_normalize_mapped_ipv4);
    tcase_add_test(rules, attempt_policy_covers_loopback_and_listener_endpoints);
    tcase_add_test(rules, self_connection_requires_matching_addresses_and_a_listener_port);
    suite_add_tcase(suite, rules);
    return suite;
}
