#include "metrics.h"

#include <stdlib.h>

enum metric_id {
    UPTIME,
    SESSIONS_TOTAL,
    SESSIONS_CURRENT,
    SESSIONS_PEAK,
    SESSIONS_REJECTED_MAX_CLIENTS,
    BYTES_CLIENT_TO_DESTINATION,
    BYTES_DESTINATION_TO_CLIENT,
    AUTH_SUCCESS,
    AUTH_FAILURE,
    MGMT_SESSIONS_CURRENT,
    MGMT_AUTH_FAILURES,
    REPLY_00,
    REPLY_01,
    REPLY_02,
    REPLY_03,
    REPLY_04,
    REPLY_05,
    REPLY_06,
    REPLY_07,
    REPLY_08,
    CONNECT_ATTEMPTS,
    CONNECT_FALLBACKS,
    RESOLVE_TOTAL,
    RESOLVE_FAILURES,
    RESOLVE_LATENCY_AVG,
    RESOLVE_LATENCY_MAX,
    FDS_IN_USE,
    LOG_DROPPED,
};

_Static_assert(LOG_DROPPED + 1 == METRICS_COUNT, "Metric IDs must cover the snapshot");

static const char *const names[METRICS_COUNT] = {
    [UPTIME] = "uptime_seconds",
    [SESSIONS_TOTAL] = "sessions_total",
    [SESSIONS_CURRENT] = "sessions_current",
    [SESSIONS_PEAK] = "sessions_peak",
    [SESSIONS_REJECTED_MAX_CLIENTS] = "sessions_rejected_max_clients",
    [BYTES_CLIENT_TO_DESTINATION] = "bytes_client_to_destination",
    [BYTES_DESTINATION_TO_CLIENT] = "bytes_destination_to_client",
    [AUTH_SUCCESS] = "auth_success",
    [AUTH_FAILURE] = "auth_failure",
    [MGMT_SESSIONS_CURRENT] = "mgmt_sessions_current",
    [MGMT_AUTH_FAILURES] = "mgmt_auth_failures",
    [REPLY_00] = "reply_00",
    [REPLY_01] = "reply_01",
    [REPLY_02] = "reply_02",
    [REPLY_03] = "reply_03",
    [REPLY_04] = "reply_04",
    [REPLY_05] = "reply_05",
    [REPLY_06] = "reply_06",
    [REPLY_07] = "reply_07",
    [REPLY_08] = "reply_08",
    [CONNECT_ATTEMPTS] = "connect_attempts",
    [CONNECT_FALLBACKS] = "connect_fallbacks",
    [RESOLVE_TOTAL] = "resolve_total",
    [RESOLVE_FAILURES] = "resolve_failures",
    [RESOLVE_LATENCY_AVG] = "resolve_latency_ms_avg",
    [RESOLVE_LATENCY_MAX] = "resolve_latency_ms_max",
    [FDS_IN_USE] = "fds_in_use",
    [LOG_DROPPED] = "log_dropped",
};

struct metrics {
    struct timespec start;
    uint64_t values[METRICS_COUNT];
    uint64_t latency_sum_high;
    uint64_t latency_sum_low;
};

struct metrics *metrics_new(const struct timespec *start) {
    struct metrics *m = malloc(sizeof(*m));
    if (m != NULL) {
        *m = (struct metrics){.start = *start};
    }
    return m;
}

void metrics_free(struct metrics *m) {
    free(m);
}

static void add(struct metrics *m, enum metric_id id, uint64_t amount) {
    uint64_t current = m->values[id];
    m->values[id] = amount > UINT64_MAX - current ? UINT64_MAX : current + amount;
}

static void decrement(struct metrics *m, enum metric_id id) {
    if (m->values[id] != 0) {
        m->values[id]--;
    }
}

void metrics_session_opened(struct metrics *m) {
    add(m, SESSIONS_TOTAL, 1);
    add(m, SESSIONS_CURRENT, 1);
    if (m->values[SESSIONS_CURRENT] > m->values[SESSIONS_PEAK]) {
        m->values[SESSIONS_PEAK] = m->values[SESSIONS_CURRENT];
    }
}

void metrics_session_closed(struct metrics *m) {
    decrement(m, SESSIONS_CURRENT);
}

void metrics_rejected_max_clients(struct metrics *m) {
    add(m, SESSIONS_REJECTED_MAX_CLIENTS, 1);
}

void metrics_bytes(struct metrics *m, uint64_t up, uint64_t down) {
    add(m, BYTES_CLIENT_TO_DESTINATION, up);
    add(m, BYTES_DESTINATION_TO_CLIENT, down);
}

void metrics_auth(struct metrics *m, bool success) {
    add(m, success ? AUTH_SUCCESS : AUTH_FAILURE, 1);
}

void metrics_mgmt_session_opened(struct metrics *m) {
    add(m, MGMT_SESSIONS_CURRENT, 1);
}

void metrics_mgmt_session_closed(struct metrics *m) {
    decrement(m, MGMT_SESSIONS_CURRENT);
}

void metrics_mgmt_auth_failure(struct metrics *m) {
    add(m, MGMT_AUTH_FAILURES, 1);
}

void metrics_reply(struct metrics *m, uint8_t code) {
    if (code <= REPLY_08 - REPLY_00) {
        add(m, (enum metric_id)(REPLY_00 + code), 1);
    }
}

void metrics_connect_attempt(struct metrics *m) {
    add(m, CONNECT_ATTEMPTS, 1);
}

void metrics_connect_fallback(struct metrics *m) {
    add(m, CONNECT_FALLBACKS, 1);
}

void metrics_resolve(struct metrics *m, bool success, uint64_t latency_ms) {
    /* Keep the sum and sample count in sync if the counter reaches its limit. */
    if (m->values[RESOLVE_TOTAL] < UINT64_MAX) {
        uint64_t previous = m->latency_sum_low;
        m->latency_sum_low += latency_ms;
        m->latency_sum_high += m->latency_sum_low < previous;
        m->values[RESOLVE_TOTAL]++;
    }
    if (!success) {
        add(m, RESOLVE_FAILURES, 1);
    }
    if (latency_ms > m->values[RESOLVE_LATENCY_MAX]) {
        m->values[RESOLVE_LATENCY_MAX] = latency_ms;
    }
}

void metrics_fd_opened(struct metrics *m) {
    add(m, FDS_IN_USE, 1);
}

void metrics_fd_closed(struct metrics *m) {
    decrement(m, FDS_IN_USE);
}

void metrics_log_dropped(struct metrics *m) {
    add(m, LOG_DROPPED, 1);
}

static uint64_t latency_average(const struct metrics *m) {
    uint64_t count = m->values[RESOLVE_TOTAL];
    if (count == 0) {
        return 0;
    }
    if (m->latency_sum_high == 0) {
        return m->latency_sum_low / count;
    }

    /* The high word is smaller than count because each sample fits in 64 bits. */
    uint64_t remainder = m->latency_sum_high;
    uint64_t quotient = 0;
    for (unsigned int bit = 64; bit-- > 0;) {
        bool carry = (remainder >> 63) != 0;
        remainder = (remainder << 1) | ((m->latency_sum_low >> bit) & 1);
        if (carry || remainder >= count) {
            remainder -= count;
            quotient |= UINT64_C(1) << bit;
        }
    }
    return quotient;
}

static uint64_t uptime_seconds(const struct timespec *start, const struct timespec *now) {
    if (now->tv_sec <= start->tv_sec) {
        return 0;
    }
    uint64_t seconds = (uint64_t)now->tv_sec - (uint64_t)start->tv_sec;
    return seconds - (now->tv_nsec < start->tv_nsec);
}

size_t metrics_snapshot(const struct metrics *m, const struct timespec *now,
                        struct metric_value out[METRICS_COUNT]) {
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        out[i] = (struct metric_value){.name = names[i], .value = m->values[i]};
    }
    out[UPTIME].value = uptime_seconds(&m->start, now);
    out[RESOLVE_LATENCY_AVG].value = latency_average(m);
    return METRICS_COUNT;
}
