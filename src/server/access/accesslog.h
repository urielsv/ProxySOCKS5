#ifndef PROXYSOCKS5_ACCESS_ACCESSLOG_H
#define PROXYSOCKS5_ACCESS_ACCESSLOG_H

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define ACCESSLOG_LINE_MAX 1024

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

#endif
