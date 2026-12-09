#include "listen.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "common/log.h"
#include "common/netutil.h"
#include "core/selector.h"

size_t listen_socks_addrs(const char *addr, uint16_t port, struct listen_addr out[2]) {
    out[0] = (struct listen_addr){0};
    if (addr != NULL) {
        if (!netutil_parse_ip(addr, port, &out[0].addr, &out[0].len)) {
            return 0;
        }
        if (out[0].addr.ss_family == AF_INET6) {
            const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)&out[0].addr;
            out[0].v6only =
                !IN6_IS_ADDR_UNSPECIFIED(&v6->sin6_addr) && !IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr);
        }
        return 1;
    }

    netutil_sockaddr_ipv4((struct in_addr){.s_addr = htonl(INADDR_ANY)}, port, &out[0].addr,
                          &out[0].len);
    out[1] = (struct listen_addr){.v6only = true, .is_default_v6 = true};
    netutil_sockaddr_ipv6(in6addr_any, port, &out[1].addr, &out[1].len);
    return 2;
}

static int close_after_error(int fd, int error) {
    if (close(fd) < 0) {
        log_emit(LOG_LEVEL_WARN, "could not close failed listener");
    }
    return error;
}

int listen_open(const struct listen_addr *a, int *fd_out) {
    int fd = socket(a->addr.ss_family, SOCK_STREAM, 0);
    if (fd < 0) {
        return errno;
    }

    const int reuse = 1;
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || selector_fd_set_nio(fd) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        return close_after_error(fd, errno);
    }

    if (a->addr.ss_family == AF_INET6) {
        int v6only = a->v6only;
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) < 0) {
            return close_after_error(fd, errno);
        }
    }

    if (bind(fd, (const struct sockaddr *)&a->addr, a->len) < 0 || listen(fd, SOMAXCONN) < 0) {
        return close_after_error(fd, errno);
    }
    *fd_out = fd;
    return 0;
}

bool listen_failure_fatal(const struct listen_addr *a, int err) {
    return err != 0 && !(a->is_default_v6 && (err == EAFNOSUPPORT || err == EADDRNOTAVAIL));
}

rlim_t listen_nofile_target(rlim_t need, rlim_t soft, rlim_t hard) {
    if (hard != RLIM_INFINITY && (need == RLIM_INFINITY || need > hard)) {
        need = hard;
    }
    if (soft == RLIM_INFINITY || (need != RLIM_INFINITY && soft >= need)) {
        return soft;
    }
    return need;
}

int listen_raise_nofile(rlim_t need, struct rlimit *after) {
    if (getrlimit(RLIMIT_NOFILE, after) < 0) {
        return errno;
    }

    rlim_t target = listen_nofile_target(need, after->rlim_cur, after->rlim_max);
    if (target != after->rlim_cur) {
        struct rlimit desired = {.rlim_cur = target, .rlim_max = after->rlim_max};
        if (setrlimit(RLIMIT_NOFILE, &desired) < 0) {
            return errno;
        }
        if (getrlimit(RLIMIT_NOFILE, after) < 0) {
            return errno;
        }
    }
    return after->rlim_cur == RLIM_INFINITY || (need != RLIM_INFINITY && after->rlim_cur >= need)
               ? 0
               : ERANGE;
}
