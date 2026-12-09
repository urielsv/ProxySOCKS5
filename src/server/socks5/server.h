#ifndef PROXYSOCKS5_SOCKS5_SERVER_H
#define PROXYSOCKS5_SOCKS5_SERVER_H

#include "core/selector.h"

struct access;
struct dest_listeners;
struct resolver;
struct socks5_server;
struct socks5_session;

struct socks5_server_deps {
    fd_selector selector;
    struct resolver *resolver;
    struct access *access;
    const struct dest_listeners *listeners;
};

struct socks5_server *socks5_server_new(const struct socks5_server_deps *deps);
/* On success the server owns fd. */
int socks5_server_listen(struct socks5_server *srv, int fd);
void socks5_server_close(struct socks5_server *srv);
void socks5_server_free(struct socks5_server *srv);
size_t socks5_server_sessions(const struct socks5_server *srv);

#endif
