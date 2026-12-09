/* Derived from reference/course-material/parches/0004-netutils.c-peque-as-utilidades.patch
 * by Juan F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_COMMON_NETUTIL_H
#define PROXYSOCKS5_COMMON_NETUTIL_H

#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#define NETUTIL_ADDRSTRLEN (INET6_ADDRSTRLEN + 8)

#ifdef MSG_NOSIGNAL
#define NETUTIL_SEND_FLAGS MSG_NOSIGNAL
#else
#define NETUTIL_SEND_FLAGS 0
#endif

/* Returns the full text length. A size of zero permits a NULL output buffer. */
int netutil_sockaddr_format(char *buf, size_t size, const struct sockaddr *sa);

/* Builds a socket address from network-order address bytes and a host-order port. */
void netutil_sockaddr_ipv4(struct in_addr address, uint16_t port, struct sockaddr_storage *out,
                           socklen_t *len);
void netutil_sockaddr_ipv6(struct in6_addr address, uint16_t port, struct sockaddr_storage *out,
                           socklen_t *len);

/* Parses an unscoped literal. On failure leaves the address and length untouched. */
bool netutil_parse_ip(const char *text, uint16_t port, struct sockaddr_storage *out,
                      socklen_t *len);

/* Returns the setsockopt result where SO_NOSIGPIPE is available, or zero otherwise. */
int netutil_set_nosigpipe(int fd);

#endif
