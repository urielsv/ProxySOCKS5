#include "server/access/accesslog.h"
#include "support/test_main.h"

#include <stdio.h>
#include <string.h>

#include "common/netutil.h"

static struct sockaddr_storage address(const char *text, uint16_t port) {
    struct sockaddr_storage out;
    socklen_t length;
    ck_assert(netutil_parse_ip(text, port, &out, &length));
    return out;
}

static void assert_record(const struct access_record *record, const char *expected) {
    char out[ACCESSLOG_LINE_MAX];
    memset(out, '!', sizeof(out));
    size_t len = accesslog_format(record, out);
    ck_assert_uint_eq(len, strlen(expected));
    ck_assert_uint_lt(len, sizeof(out));
    ck_assert_str_eq(out, expected);
}

/* FR-041, ADR-0010 */
START_TEST(format_matches_the_adr_example) {
    struct sockaddr_storage client = address("192.0.2.7", 51544);
    struct sockaddr_storage connected = address("93.184.215.14", 443);
    struct access_record record = {
        .started = 1796396531,
        .duration_ms = 2413,
        .username = (const uint8_t *)"alice",
        .username_len = 5,
        .client = (const struct sockaddr *)&client,
        .requested = {.kind = ACCESS_DEST_DOMAIN,
                      .addr.domain = {(const uint8_t *)"example.org", 11},
                      .port = 443},
        .connected = (const struct sockaddr *)&connected,
        .outcome = ACCESS_OUTCOME_REPLY,
        .reply = 0,
        .bytes_up = 1532,
        .bytes_down = 48211,
    };

    assert_record(&record, "2026-12-04T15:02:11Z alice 192.0.2.7:51544 example.org:443 "
                           "93.184.215.14:443 0x00 1532 48211 2.413\n");
}
END_TEST

/* FR-040, FR-041 */
START_TEST(format_addresses) {
    struct sockaddr_storage client = address("2001:db8::2", 50000);
    struct sockaddr_storage connected = address("::ffff:192.0.2.8", 1080);
    struct sockaddr_storage requested = address("2001:db8::3", 8080);
    struct access_record record = {
        .duration_ms = 9,
        .client = (const struct sockaddr *)&client,
        .requested = {.kind = ACCESS_DEST_IPV6,
                      .addr.v6 = ((const struct sockaddr_in6 *)&requested)->sin6_addr,
                      .port = 8080},
        .connected = (const struct sockaddr *)&connected,
        .outcome = ACCESS_OUTCOME_NO_REPLY,
    };
    assert_record(&record, "1970-01-01T00:00:00Z - [2001:db8::2]:50000 [2001:db8::3]:8080 "
                           "[::ffff:192.0.2.8]:1080 - 0 0 0.009\n");

    requested = address("198.51.100.1", 8080);
    record.requested.kind = ACCESS_DEST_IPV4;
    record.requested.addr.v4 = ((const struct sockaddr_in *)&requested)->sin_addr;
    record.connected = NULL;
    record.outcome = ACCESS_OUTCOME_REPLY;
    record.reply = 8;
    record.bytes_up = UINT64_MAX;
    record.bytes_down = UINT64_MAX;
    record.duration_ms = UINT64_MAX;
    assert_record(&record,
                  "1970-01-01T00:00:00Z - [2001:db8::2]:50000 198.51.100.1:8080 - "
                  "0x08 18446744073709551615 18446744073709551615 18446744073709551.615\n");
}
END_TEST

/* FR-040, FR-042, NFR-013 */
START_TEST(format_auth_fail) {
    const uint8_t raw[] = {'b', 'a', 'd', '\r', '\n', ' ', '\0', 0x7f, 0xff, 'x'};
    struct access_record record = {.outcome = ACCESS_OUTCOME_AUTH_FAIL};
    assert_record(&record, "1970-01-01T00:00:00Z - - - - auth-fail 0 0 0.000\n");
    record.username = raw;
    record.username_len = sizeof(raw);
    assert_record(&record, "1970-01-01T00:00:00Z bad\\x0D\\x0A\\x20\\x00\\x7F\\xFFx "
                           "- - - auth-fail 0 0 0.000\n");

    record.username_len = 0;
    record.outcome = ACCESS_OUTCOME_NO_REPLY;
    record.requested = (struct access_dest){
        .kind = ACCESS_DEST_DOMAIN,
        .addr.domain = {raw, sizeof(raw)},
        .port = 80,
    };
    assert_record(&record, "1970-01-01T00:00:00Z - - bad\\x0D\\x0A\\x20\\x00\\x7F\\xFFx:80 "
                           "- - 0 0 0.000\n");
    record.requested.addr.domain.len = 0;
    assert_record(&record, "1970-01-01T00:00:00Z - - - - - 0 0 0.000\n");
}
END_TEST

/* FR-041, NFR-003, NFR-013 */
START_TEST(format_truncate) {
    uint8_t domain[255];
    uint8_t username[255];
    memset(domain, 0xff, sizeof(domain));
    memset(username, 'u', sizeof(username));
    username[252] = '\n';
    struct access_record record = {
        .username = username,
        .username_len = sizeof(username),
        .requested = {.kind = ACCESS_DEST_DOMAIN,
                      .addr.domain = {domain, sizeof(domain)},
                      .port = 65535},
        .outcome = ACCESS_OUTCOME_NO_REPLY,
    };

    char escaped[255];
    for (size_t i = 0; i < 63; i++) {
        memcpy(escaped + i * 4, "\\xFF", 4);
    }
    memcpy(escaped + 252, "..", 3);
    char expected[ACCESSLOG_LINE_MAX];
    int len = snprintf(expected, sizeof(expected),
                       "1970-01-01T00:00:00Z %.*s.. - %s:65535 "
                       "- - 0 0 0.000\n",
                       252, (const char *)username, escaped);
    ck_assert_int_gt(len, 0);
    ck_assert_uint_lt((size_t)len, sizeof(expected));
    assert_record(&record, expected);

    memset(username, 'u', sizeof(username));
    len = snprintf(expected, sizeof(expected),
                   "1970-01-01T00:00:00Z %.*s - %s:65535 "
                   "- - 0 0 0.000\n",
                   255, (const char *)username, escaped);
    ck_assert_int_gt(len, 0);
    ck_assert_uint_lt((size_t)len, sizeof(expected));
    assert_record(&record, expected);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("accesslog");
    TCase *format = tcase_create("format");
    tcase_add_test(format, format_matches_the_adr_example);
    tcase_add_test(format, format_addresses);
    tcase_add_test(format, format_auth_fail);
    tcase_add_test(format, format_truncate);
    suite_add_tcase(suite, format);
    return suite;
}
