#include "server/access/metrics.h"
#include "support/test_main.h"

#include <string.h>

static const char *const names[] = {
    "uptime_seconds",
    "sessions_total",
    "sessions_current",
    "sessions_peak",
    "sessions_rejected_max_clients",
    "bytes_client_to_destination",
    "bytes_destination_to_client",
    "auth_success",
    "auth_failure",
    "mgmt_sessions_current",
    "mgmt_auth_failures",
    "reply_00",
    "reply_01",
    "reply_02",
    "reply_03",
    "reply_04",
    "reply_05",
    "reply_06",
    "reply_07",
    "reply_08",
    "connect_attempts",
    "connect_fallbacks",
    "resolve_total",
    "resolve_failures",
    "resolve_latency_ms_avg",
    "resolve_latency_ms_max",
    "fds_in_use",
    "log_dropped",
};

static uint64_t value(const struct metric_value snapshot[METRICS_COUNT], const char *name) {
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        if (strcmp(snapshot[i].name, name) == 0) {
            return snapshot[i].value;
        }
    }
    ck_abort_msg("Missing metric %s", name);
    return 0;
}

static const struct timespec start = {.tv_sec = 10, .tv_nsec = 900000000};

/* FR-020, FR-021, FR-022, FR-034 */
START_TEST(snapshot_names_follow_s5mp_order_and_values_reset) {
    struct metrics *first = metrics_new(&start);
    ck_assert_ptr_nonnull(first);
    metrics_session_opened(first);
    metrics_bytes(first, 100, 30);
    metrics_free(first);

    struct metrics *m = metrics_new(&start);
    struct metric_value snapshot[METRICS_COUNT];
    ck_assert_ptr_nonnull(m);
    ck_assert_uint_eq(METRICS_COUNT, sizeof(names) / sizeof(names[0]));
    ck_assert_uint_eq(metrics_snapshot(m, &start, snapshot), METRICS_COUNT);
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        ck_assert_str_eq(snapshot[i].name, names[i]);
        ck_assert_uint_eq(snapshot[i].value, 0);
    }
    metrics_free(m);
}
END_TEST

/* FR-020, FR-021, NFR-013 */
START_TEST(event_counts_peak_and_gauge_floors) {
    struct metrics *m = metrics_new(&start);
    struct metric_value snapshot[METRICS_COUNT];
    ck_assert_ptr_nonnull(m);

    metrics_session_closed(m);
    metrics_session_opened(m);
    metrics_session_opened(m);
    metrics_session_opened(m);
    metrics_session_closed(m);
    metrics_session_closed(m);
    metrics_session_closed(m);
    metrics_session_closed(m);
    metrics_session_opened(m);
    metrics_rejected_max_clients(m);
    metrics_bytes(m, 9, 17);
    metrics_bytes(m, 11, 5);
    metrics_auth(m, true);
    metrics_auth(m, false);
    metrics_auth(m, false);

    metrics_mgmt_session_closed(m);
    metrics_mgmt_session_opened(m);
    metrics_mgmt_session_opened(m);
    metrics_mgmt_session_closed(m);
    metrics_mgmt_session_closed(m);
    metrics_mgmt_session_closed(m);
    metrics_mgmt_session_opened(m);
    metrics_mgmt_auth_failure(m);

    for (uint8_t code = 0; code <= 8; code++) {
        for (uint8_t count = 0; count <= code; count++) {
            metrics_reply(m, code);
        }
    }

    metrics_connect_attempt(m);
    metrics_connect_attempt(m);
    metrics_connect_fallback(m);
    metrics_fd_closed(m);
    metrics_fd_opened(m);
    metrics_fd_closed(m);
    metrics_fd_closed(m);
    metrics_fd_opened(m);
    metrics_log_dropped(m);

    ck_assert_uint_eq(metrics_snapshot(m, &start, snapshot), METRICS_COUNT);
    ck_assert_uint_eq(value(snapshot, "sessions_total"), 4);
    ck_assert_uint_eq(value(snapshot, "sessions_current"), 1);
    ck_assert_uint_eq(value(snapshot, "sessions_peak"), 3);
    ck_assert_uint_eq(value(snapshot, "sessions_rejected_max_clients"), 1);
    ck_assert_uint_eq(value(snapshot, "bytes_client_to_destination"), 20);
    ck_assert_uint_eq(value(snapshot, "bytes_destination_to_client"), 22);
    ck_assert_uint_eq(value(snapshot, "auth_success"), 1);
    ck_assert_uint_eq(value(snapshot, "auth_failure"), 2);
    ck_assert_uint_eq(value(snapshot, "mgmt_sessions_current"), 1);
    ck_assert_uint_eq(value(snapshot, "mgmt_auth_failures"), 1);
    ck_assert_uint_eq(value(snapshot, "connect_attempts"), 2);
    ck_assert_uint_eq(value(snapshot, "connect_fallbacks"), 1);
    ck_assert_uint_eq(value(snapshot, "fds_in_use"), 1);
    ck_assert_uint_eq(value(snapshot, "log_dropped"), 1);

    for (uint8_t code = 0; code <= 8; code++) {
        char name[] = "reply_00";
        name[7] = (char)('0' + code);
        ck_assert_uint_eq(value(snapshot, name), code + 1);
    }
    for (unsigned code = 9; code <= UINT8_MAX; code++) {
        metrics_reply(m, (uint8_t)code);
    }
    struct metric_value after[METRICS_COUNT];
    ck_assert_uint_eq(metrics_snapshot(m, &start, after), METRICS_COUNT);
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        ck_assert_uint_eq(after[i].value, snapshot[i].value);
    }
    metrics_free(m);
}
END_TEST

/* FR-021 */
START_TEST(resolution_latency_and_monotonic_uptime) {
    struct metrics *m = metrics_new(&start);
    struct metric_value snapshot[METRICS_COUNT];
    ck_assert_ptr_nonnull(m);
    metrics_resolve(m, true, 10);
    metrics_resolve(m, false, 20);
    metrics_resolve(m, true, 14);

    struct timespec now = {.tv_sec = 13, .tv_nsec = 100000000};
    ck_assert_uint_eq(metrics_snapshot(m, &now, snapshot), METRICS_COUNT);
    ck_assert_uint_eq(value(snapshot, "resolve_total"), 3);
    ck_assert_uint_eq(value(snapshot, "resolve_failures"), 1);
    ck_assert_uint_eq(value(snapshot, "resolve_latency_ms_avg"), 14);
    ck_assert_uint_eq(value(snapshot, "resolve_latency_ms_max"), 20);
    ck_assert_uint_eq(value(snapshot, "uptime_seconds"), 2);

    now = (struct timespec){.tv_sec = 11, .tv_nsec = 900000000};
    ck_assert_uint_eq(metrics_snapshot(m, &now, snapshot), METRICS_COUNT);
    ck_assert_uint_eq(value(snapshot, "uptime_seconds"), 1);
    now = (struct timespec){.tv_sec = 10, .tv_nsec = 899999999};
    ck_assert_uint_eq(metrics_snapshot(m, &now, snapshot), METRICS_COUNT);
    ck_assert_uint_eq(value(snapshot, "uptime_seconds"), 0);
    metrics_free(m);
}
END_TEST

/* FR-021 */
START_TEST(large_counters_and_latency_do_not_wrap) {
    struct metrics *m = metrics_new(&start);
    struct metric_value snapshot[METRICS_COUNT];
    ck_assert_ptr_nonnull(m);
    metrics_bytes(m, UINT64_MAX, UINT64_MAX - 1);
    metrics_bytes(m, 10, 20);
    metrics_resolve(m, true, UINT64_MAX);
    metrics_resolve(m, false, UINT64_MAX);
    metrics_resolve(m, true, 0);
    ck_assert_uint_eq(metrics_snapshot(m, &start, snapshot), METRICS_COUNT);
    ck_assert_uint_eq(value(snapshot, "bytes_client_to_destination"), UINT64_MAX);
    ck_assert_uint_eq(value(snapshot, "bytes_destination_to_client"), UINT64_MAX);
    ck_assert_uint_eq(value(snapshot, "resolve_latency_ms_avg"), UINT64_C(12297829382473034410));
    ck_assert_uint_eq(value(snapshot, "resolve_latency_ms_max"), UINT64_MAX);
    metrics_free(m);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("metrics");
    TCase *cases = tcase_create("snapshot");
    tcase_add_test(cases, snapshot_names_follow_s5mp_order_and_values_reset);
    tcase_add_test(cases, event_counts_peak_and_gauge_floors);
    tcase_add_test(cases, resolution_latency_and_monotonic_uptime);
    tcase_add_test(cases, large_counters_and_latency_do_not_wrap);
    suite_add_tcase(suite, cases);
    return suite;
}
