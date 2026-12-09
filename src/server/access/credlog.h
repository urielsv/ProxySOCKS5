#ifndef PROXYSOCKS5_SERVER_ACCESS_CREDLOG_H
#define PROXYSOCKS5_SERVER_ACCESS_CREDLOG_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

struct sockaddr;

struct credential_record {
    time_t when;
    const uint8_t *socks_user;
    size_t socks_user_len;
    const struct sockaddr *destination;
    const char *protocol;
    const uint8_t *username;
    size_t username_len;
    const uint8_t *password;
    size_t password_len;
};

struct credential_sink {
    void (*report)(struct credential_sink *self, const struct credential_record *r);
};

#endif
