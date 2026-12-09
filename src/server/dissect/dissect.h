#ifndef PROXYSOCKS5_DISSECT_DISSECT_H
#define PROXYSOCKS5_DISSECT_DISSECT_H

#include "server/access/credlog.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

enum relay_dir { RELAY_CLIENT_TO_DEST, RELAY_DEST_TO_CLIENT };

struct dissector {
    const char *name;
    bool (*matches)(const struct sockaddr *dest);
    void *(*init)(void);
    void (*feed)(void *state, enum relay_dir dir, const uint8_t *bytes, size_t len,
                 struct credential_sink *sink);
    void (*destroy)(void *state);
};

const struct dissector *dissect_find(const struct sockaddr *dest); /* first match, or NULL */

#endif
