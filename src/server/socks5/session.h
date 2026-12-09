#ifndef PROXYSOCKS5_SOCKS5_SESSION_H
#define PROXYSOCKS5_SOCKS5_SESSION_H

#include <sys/socket.h>

#include "server.h"

struct socks5_session_link {
    struct socks5_session *session;
    struct socks5_session_link *prev, *next;
};

/* On failure the caller retains client_fd. */
struct socks5_session *socks5_session_new(struct socks5_server *srv,
                                          const struct socks5_server_deps *deps, int client_fd,
                                          const struct sockaddr *client, socklen_t len);
void socks5_session_end(struct socks5_session *s);
void socks5_server_session_started(struct socks5_server *srv, struct socks5_session_link *link);
void socks5_server_session_ended(struct socks5_server *srv, struct socks5_session_link *link);

#endif
