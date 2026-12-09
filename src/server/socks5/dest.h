#ifndef PROXYSOCKS5_SOCKS5_DEST_H
#define PROXYSOCKS5_SOCKS5_DEST_H

#include "request.h"

enum dest_verdict { DEST_OK, DEST_INVALID, DEST_DENIED };

struct dest_target {
    bool is_name;
    char name[256]; /* NUL-terminated copy when is_name; bytes are 0x21..0x7E */
    uint16_t port;
    struct sockaddr_storage addr; /* when !is_name: AF_INET, or AF_INET6 that is not IPv4-mapped */
    socklen_t addr_len;
};

#define DEST_LISTENERS_MAX 3 /* two SOCKS listeners and one management listener */
struct dest_listener {
    struct sockaddr_storage addr;
    socklen_t len;
    bool wildcard;
};
struct dest_listeners {
    struct dest_listener items[DEST_LISTENERS_MAX];
    size_t n;
};

enum dest_verdict dest_from_request(const struct request_dest *in, struct dest_target *out);
void dest_normalize(struct sockaddr_storage *a, socklen_t *len); /* ::ffff:a.b.c.d → AF_INET */
enum dest_verdict dest_check_address(const struct sockaddr *a, const struct dest_listeners *l,
                                     bool allow_loopback);
bool dest_is_self(const struct sockaddr *local, const struct sockaddr *peer,
                  const struct dest_listeners *l);

#endif
