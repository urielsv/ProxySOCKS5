#ifndef PROXYSOCKS5_ACCESS_ACCESSLOG_H
#define PROXYSOCKS5_ACCESS_ACCESSLOG_H

#include "core/selector.h"

#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define ACCESSLOG_LINE_MAX         1024
#define ACCESSLOG_CAPACITY_DEFAULT 1024
#define ACCESSLOG_CHUNK            4096

struct metrics;

enum access_outcome { ACCESS_OUTCOME_REPLY, ACCESS_OUTCOME_NO_REPLY, ACCESS_OUTCOME_AUTH_FAIL };
enum access_dest_kind { ACCESS_DEST_NONE, ACCESS_DEST_IPV4, ACCESS_DEST_IPV6, ACCESS_DEST_DOMAIN };

struct access_dest {
    enum access_dest_kind kind;
    union {
        struct in_addr v4;
        struct in6_addr v6;
        struct {
            const uint8_t *name;
            uint8_t len;
        } domain;
    } addr;
    uint16_t port;
};

struct access_record {
    time_t started;
    uint64_t duration_ms;
    const uint8_t *username;
    size_t username_len;
    const struct sockaddr *client;
    struct access_dest requested;
    const struct sockaddr *connected;
    enum access_outcome outcome;
    uint8_t reply;
    uint64_t bytes_up, bytes_down;
};

/* Returns bytes including LF and excluding NUL, or 0 with an empty output on failure. */
size_t accesslog_format(const struct access_record *r, char out[ACCESSLOG_LINE_MAX]);

struct accesslog *accesslog_new(size_t capacity, struct metrics *m);
void accesslog_free(struct accesslog *log);

void accesslog_append(struct accesslog *log, const struct access_record *r);
/* 0, or -1 with the previous file status flags restored. Never closes fd. */
int accesslog_attach(struct accesslog *log, fd_selector s, int fd);
void accesslog_detach(struct accesslog *log);
bool accesslog_pending(const struct accesslog *log);

uint64_t accesslog_end(const struct accesslog *log);
uint64_t accesslog_first(const struct accesslog *log, size_t n);
bool accesslog_get(const struct accesslog *log, uint64_t seq, const char **line, size_t *len);

#endif
