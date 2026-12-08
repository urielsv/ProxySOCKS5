/* Derived from reference/course-material/parches/0004-netutils.c-peque-as-utilidades.patch
 * by Juan F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "common/netutil.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

int netutil_sockaddr_format(char *buf, size_t size, const struct sockaddr *sa) {
    const void *address;
    unsigned port;
    const char *format;

    if (sa != NULL && sa->sa_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)sa;
        address = &v4->sin_addr;
        port = ntohs(v4->sin_port);
        format = "%s:%u";
    } else if (sa != NULL && sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)sa;
        address = &v6->sin6_addr;
        port = ntohs(v6->sin6_port);
        format = "[%s]:%u";
    } else {
        return snprintf(buf, size, "-");
    }

    char text[INET6_ADDRSTRLEN];
    char full[NETUTIL_ADDRSTRLEN];
    if (inet_ntop(sa->sa_family, address, text, sizeof text) == NULL) {
        return snprintf(buf, size, "-");
    }
    const int length = snprintf(full, sizeof full, format, text, port);
    return snprintf(buf, size, "%s", length < 0 || (size_t)length >= sizeof full ? "-" : full);
}

bool netutil_parse_ip(const char *text, uint16_t port, struct sockaddr_storage *out,
                      socklen_t *len) {
    /* Darwin accepts IPv6 zone suffixes and may look up their interfaces. */
    if (text == NULL || strchr(text, '%') != NULL) {
        return false;
    }

    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons(port)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons(port)};
#ifdef __APPLE__
    v4.sin_len = sizeof v4;
    v6.sin6_len = sizeof v6;
#endif

    const void *address;
    socklen_t length;
    if (inet_pton(AF_INET, text, &v4.sin_addr) == 1) {
        address = &v4;
        length = sizeof v4;
    } else if (inet_pton(AF_INET6, text, &v6.sin6_addr) == 1) {
        address = &v6;
        length = sizeof v6;
    } else {
        return false;
    }

    memset(out, 0, sizeof *out);
    memcpy(out, address, length);
    *len = length;
    return true;
}

int netutil_set_nosigpipe(int fd) {
#ifdef SO_NOSIGPIPE
    const int enabled = 1;
    return setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof enabled);
#else
    (void)fd;
    return 0;
#endif
}
