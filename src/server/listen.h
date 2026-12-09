#ifndef PROXYSOCKS5_SERVER_LISTEN_H
#define PROXYSOCKS5_SERVER_LISTEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/socket.h>

struct listen_addr {
    struct sockaddr_storage addr;
    socklen_t len;
    bool v6only;
    bool is_default_v6;
};

size_t listen_socks_addrs(const char *addr, uint16_t port, struct listen_addr out[2]);
/* Returns an errno value on failure and leaves fd_out untouched. */
int listen_open(const struct listen_addr *a, int *fd_out);
bool listen_failure_fatal(const struct listen_addr *a, int err);
rlim_t listen_nofile_target(rlim_t need, rlim_t soft, rlim_t hard);
/* Returns an errno value on failure or ERANGE when the hard limit prevents meeting need. */
int listen_raise_nofile(rlim_t need, struct rlimit *after);

#endif
