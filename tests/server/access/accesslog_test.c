#include "server/access/accesslog.h"
#include "server/access/metrics.h"
#include "support/test_main.h"

#include "common/log.h"
#include "common/netutil.h"
#include "core/selector.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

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

static uint64_t log_dropped(struct metrics *m) {
    struct metric_value snapshot[METRICS_COUNT];
    const struct timespec now = {0};
    ck_assert_uint_eq(metrics_snapshot(m, &now, snapshot), METRICS_COUNT);
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        if (strcmp(snapshot[i].name, "log_dropped") == 0) {
            return snapshot[i].value;
        }
    }
    ck_abort_msg("missing log_dropped");
    return 0;
}

static struct access_record record_at(uint64_t n) {
    struct access_record record = {.duration_ms = n};
    return record;
}

static void expect_record(const struct accesslog *log, uint64_t seq, uint64_t n) {
    char expected[ACCESSLOG_LINE_MAX];
    const struct access_record record = record_at(n);
    const size_t len = accesslog_format(&record, expected);
    const char *line = NULL;
    size_t got = 0;
    ck_assert(accesslog_get(log, seq, &line, &got));
    ck_assert_uint_eq(got, len);
    ck_assert_mem_eq(line, expected, len);
}

/* FR-043 */
START_TEST(ring_answers_the_last_held_records_without_io) {
    const struct timespec start = {0};
    struct metrics *m = metrics_new(&start);
    struct accesslog *log = accesslog_new(2, m);
    ck_assert_ptr_nonnull(m);
    ck_assert_ptr_nonnull(log);
    ck_assert_ptr_null(accesslog_new(0, m));

    for (uint64_t n = 0; n < 3; n++) {
        const struct access_record record = record_at(n);
        accesslog_append(log, &record);
    }

    ck_assert_uint_eq(log_dropped(m), 0);
    ck_assert_uint_eq(accesslog_end(log), 3);
    ck_assert_uint_eq(accesslog_first(log, 10), 1);
    ck_assert_uint_eq(accesslog_first(log, 1), 2);
    ck_assert_uint_eq(accesslog_first(log, 0), 3);
    ck_assert(!accesslog_get(log, 0, &(const char *){NULL}, &(size_t){0}));
    expect_record(log, 1, 1);
    expect_record(log, 2, 2);
    ck_assert(!accesslog_pending(log));

    accesslog_free(log);
    metrics_free(m);
    accesslog_free(NULL);
}
END_TEST

/* FR-040, ADR-0010 */
START_TEST(ring_drops_the_oldest_undrained_record) {
    const struct timespec start = {0};
    struct metrics *m = metrics_new(&start);
    struct accesslog *log = accesslog_new(2, m);
    fd_selector s = selector_new(0);
    int fds[2];
    ck_assert_ptr_nonnull(log);
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), 0);

    for (uint64_t n = 0; n < 3; n++) {
        const struct access_record record = record_at(n);
        accesslog_append(log, &record);
    }

    ck_assert_uint_eq(log_dropped(m), 1);
    ck_assert(!accesslog_get(log, 0, &(const char *){NULL}, &(size_t){0}));
    expect_record(log, 1, 1);
    expect_record(log, 2, 2);
    ck_assert(accesslog_pending(log));

    accesslog_free(log);
    selector_destroy(s);
    metrics_free(m);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

/* NFR-007, C-005 */
START_TEST(drain_writes_one_chunk_per_callback) {
    const struct timespec start = {0};
    struct metrics *m = metrics_new(&start);
    struct accesslog *log = accesslog_new(200, m);
    fd_selector s = selector_new(0);
    int fds[2];
    const int send_buffer = 256 * 1024;
    char line[ACCESSLOG_LINE_MAX];
    const struct access_record sample = record_at(0);
    const size_t line_len = accesslog_format(&sample, line);
    ck_assert_ptr_nonnull(log);
    ck_assert_ptr_nonnull(s);
    ck_assert_uint_gt(line_len, 0);
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ck_assert_int_eq(setsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof send_buffer),
                     0);
    int actual = 0;
    socklen_t actual_len = sizeof actual;
    ck_assert_int_eq(getsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &actual, &actual_len), 0);
    ck_assert_int_ge(actual, ACCESSLOG_CHUNK);
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), 0);

    const int count = 150;
    for (int n = 0; n < count; n++) {
        const struct access_record record = record_at((uint64_t)n);
        accesslog_append(log, &record);
    }
    const size_t per_chunk = (ACCESSLOG_CHUNK / line_len) * line_len;
    const size_t total = (size_t)count * line_len;
    ck_assert_uint_gt(total, per_chunk);

    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    char buf[65536];
    ck_assert_int_eq(fcntl(fds[1], F_SETFL, O_NONBLOCK), 0);
    ssize_t first = recv(fds[1], buf, sizeof buf, MSG_PEEK);
    ck_assert_int_eq(first, (int)per_chunk);
    ck_assert(accesslog_pending(log));

    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ssize_t second = recv(fds[1], buf, sizeof buf, MSG_PEEK);
    ck_assert_int_gt(second, first);
    ck_assert_uint_le((size_t)(second - first), ACCESSLOG_CHUNK);

    accesslog_free(log);
    selector_destroy(s);
    metrics_free(m);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

struct capture {
    char data[8192];
    size_t len;
};

static void read_one_byte(struct selector_key *key) {
    struct capture *capture = key->data;
    char byte;
    const ssize_t n = read(key->fd, &byte, 1);
    if (n == 1) {
        ck_assert_uint_lt(capture->len, sizeof capture->data);
        capture->data[capture->len++] = byte;
        return;
    }
    ck_assert(n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
}

/* NFR-007, C-005, FR-043 */
START_TEST(drain_resumes_a_partial_write_and_keeps_drained_records) {
    const struct timespec start = {0};
    struct metrics *m = metrics_new(&start);
    struct accesslog *log = accesslog_new(4, m);
    fd_selector s = selector_new(0);
    int fds[2];
    const int send_buffer = 1024;
    struct capture capture = {0};
    const fd_handler reader = {.handle_read = read_one_byte};
    char expected[2048];
    size_t expected_len = 0;
    ck_assert_ptr_nonnull(log);
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ck_assert_int_eq(setsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof send_buffer),
                     0);
    ck_assert_int_eq(selector_fd_set_nio(fds[1]), 0);
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), 0);
    ck_assert_int_eq(selector_register(s, fds[1], &reader, OP_READ, &capture, NULL),
                     SELECTOR_SUCCESS);

    for (uint64_t n = 0; n < 4; n++) {
        const struct access_record record = record_at(n);
        char line[ACCESSLOG_LINE_MAX];
        const size_t len = accesslog_format(&record, line);
        ck_assert_uint_le(expected_len + len, sizeof expected);
        memcpy(expected + expected_len, line, len);
        expected_len += len;
        accesslog_append(log, &record);
    }

    bool finished = false;
    for (int i = 0; i < 4000 && !finished; i++) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
        finished = !accesslog_pending(log) && capture.len == expected_len;
    }
    ck_assert(finished);
    ck_assert_mem_eq(capture.data, expected, expected_len);
    expect_record(log, 0, 0);
    expect_record(log, 3, 3);

    accesslog_free(log);
    selector_destroy(s);
    metrics_free(m);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

/* ADR-0010, NFR-017 */
START_TEST(drain_failure_stops_and_still_answers_queries) {
    const struct timespec start = {0};
    struct metrics *m = metrics_new(&start);
    struct accesslog *log = accesslog_new(4, m);
    fd_selector s = selector_new(0);
    int fds[2];
    int logs[2];
    char logged[512];
    ck_assert_ptr_nonnull(log);
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ck_assert_int_eq(pipe(logs), 0);
    ck_assert_int_eq(fcntl(logs[0], F_SETFL, O_NONBLOCK), 0);
    log_init("socks5d", logs[1]);
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), 0);
    const struct access_record record = record_at(7);
    accesslog_append(log, &record);
    ck_assert(signal(SIGPIPE, SIG_IGN) != SIG_ERR);
    ck_assert_int_eq(close(fds[1]), 0);
    fds[1] = -1;

    bool failed = false;
    for (int i = 0; i < 8 && !failed; i++) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
        failed = !accesslog_pending(log);
    }
    ck_assert(failed);
    expect_record(log, 0, 7);
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), -1);

    ssize_t n = read(logs[0], logged, sizeof logged - 1);
    ck_assert_int_gt(n, 0);
    logged[n] = '\0';
    ck_assert_ptr_nonnull(strstr(logged, "access log write failed"));

    accesslog_free(log);
    selector_destroy(s);
    metrics_free(m);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(logs[0]), 0);
    ck_assert_int_eq(close(logs[1]), 0);
}
END_TEST

/* FR-012 */
START_TEST(detach_restores_the_original_status_flags) {
    struct accesslog *log = accesslog_new(2, NULL);
    fd_selector s = selector_new(0);
    int fds[2];
    ck_assert_ptr_nonnull(log);
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    const int original = fcntl(fds[0], F_GETFL);
    ck_assert_int_ge(original, 0);
    ck_assert_int_eq(fcntl(fds[0], F_SETFL, original & ~O_NONBLOCK), 0);
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), 0);
    ck_assert_int_ne(fcntl(fds[0], F_GETFL) & O_NONBLOCK, 0);

    accesslog_detach(log);
    ck_assert_int_eq(fcntl(fds[0], F_GETFL), original & ~O_NONBLOCK);
    ck_assert(!accesslog_pending(log));
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), 0);
    accesslog_detach(log);
    ck_assert_int_eq(fcntl(fds[0], F_GETFL), original & ~O_NONBLOCK);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);

    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    const int blocked = fcntl(fds[0], F_GETFL);
    static const fd_handler taken = {0};
    ck_assert_int_eq(selector_register(s, fds[0], &taken, OP_NOOP, NULL, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(accesslog_attach(log, s, fds[0]), -1);
    ck_assert_int_eq(fcntl(fds[0], F_GETFL), blocked);

    accesslog_free(log);
    selector_destroy(s);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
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

    TCase *ring = tcase_create("ring");
    tcase_add_test(ring, ring_answers_the_last_held_records_without_io);
    tcase_add_test(ring, ring_drops_the_oldest_undrained_record);
    tcase_add_test(ring, drain_writes_one_chunk_per_callback);
    tcase_add_test(ring, drain_resumes_a_partial_write_and_keeps_drained_records);
    tcase_add_test(ring, drain_failure_stops_and_still_answers_queries);
    tcase_add_test(ring, detach_restores_the_original_status_flags);
    suite_add_tcase(suite, ring);
    return suite;
}
