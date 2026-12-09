#ifndef PROXYSOCKS5_ACCESS_METRICS_H
#define PROXYSOCKS5_ACCESS_METRICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define METRICS_COUNT 28

struct metrics;

struct metric_value {
    const char *name;
    uint64_t value;
};

/* Both timestamps come from CLOCK_MONOTONIC. */
struct metrics *metrics_new(const struct timespec *start);
void metrics_free(struct metrics *m);

void metrics_session_opened(struct metrics *m);
void metrics_session_closed(struct metrics *m);
void metrics_rejected_max_clients(struct metrics *m);
void metrics_bytes(struct metrics *m, uint64_t up, uint64_t down);
void metrics_auth(struct metrics *m, bool success);
void metrics_mgmt_session_opened(struct metrics *m);
void metrics_mgmt_session_closed(struct metrics *m);
void metrics_mgmt_auth_failure(struct metrics *m);
void metrics_reply(struct metrics *m, uint8_t code);
void metrics_connect_attempt(struct metrics *m);
void metrics_connect_fallback(struct metrics *m);
void metrics_resolve(struct metrics *m, bool success, uint64_t latency_ms);
void metrics_fd_opened(struct metrics *m);
void metrics_fd_closed(struct metrics *m);
void metrics_log_dropped(struct metrics *m);

size_t metrics_snapshot(const struct metrics *m, const struct timespec *now,
                        struct metric_value out[METRICS_COUNT]);

#endif
