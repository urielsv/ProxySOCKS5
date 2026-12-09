#include "dest.h"

#include <string.h>

#include "common/netutil.h"

struct address_view {
    const uint8_t *bytes;
    size_t size;
    uint16_t port;
};

static struct address_view view(const struct sockaddr *a) {
    switch (a->sa_family) {
    case AF_INET: {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)a;
        return (struct address_view){(const uint8_t *)&v4->sin_addr, 4, v4->sin_port};
    }
    case AF_INET6: {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)a;
        if (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr)) {
            return (struct address_view){v6->sin6_addr.s6_addr + 12, 4, v6->sin6_port};
        }
        return (struct address_view){v6->sin6_addr.s6_addr, 16, v6->sin6_port};
    }
    default:
        return (struct address_view){0};
    }
}

static bool same_address(struct address_view a, struct address_view b) {
    return a.size != 0 && a.size == b.size && memcmp(a.bytes, b.bytes, a.size) == 0;
}

static bool valid_address(struct address_view address) {
    static const uint8_t unspecified[16];
    return address.size != 0 && memcmp(address.bytes, unspecified, address.size) != 0;
}

void dest_normalize(struct sockaddr_storage *a, socklen_t *len) {
    if (a->ss_family == AF_INET6 && *len >= sizeof(struct sockaddr_in6)) {
        struct address_view source = view((const struct sockaddr *)a);
        if (source.size == 4) {
            struct in_addr v4;
            memcpy(&v4, source.bytes, sizeof(v4));
            netutil_sockaddr_ipv4(v4, ntohs(source.port), a, len);
        }
    }
}

static bool read_destination(const struct request_dest *in, struct dest_target *target) {
    switch (in->atyp) {
    case REQUEST_ATYP_IPV4: {
        struct in_addr v4;
        if (in->len != sizeof(v4)) {
            return false;
        }
        memcpy(&v4, in->addr, sizeof(v4));
        netutil_sockaddr_ipv4(v4, in->port, &target->addr, &target->addr_len);
        return true;
    }
    case REQUEST_ATYP_IPV6: {
        struct in6_addr v6;
        if (in->len != sizeof(v6)) {
            return false;
        }
        memcpy(&v6, in->addr, sizeof(v6));
        netutil_sockaddr_ipv6(v6, in->port, &target->addr, &target->addr_len);
        return true;
    }
    case REQUEST_ATYP_DOMAIN:
        if (in->len == 0 || (in->len == 1 && in->addr[0] == '.')) {
            return false;
        }
        for (size_t i = 0; i < in->len; i++) {
            if (in->addr[i] <= 0x20 || in->addr[i] >= 0x7f) {
                return false;
            }
        }
        memcpy(target->name, in->addr, in->len);
        target->name[in->len] = '\0';
        target->is_name =
            !netutil_parse_ip(target->name, in->port, &target->addr, &target->addr_len);
        return true;
    default:
        return false;
    }
}

enum dest_verdict dest_from_request(const struct request_dest *in, struct dest_target *out) {
    struct dest_target target = {.port = in->port};
    if (in->port == 0 || !read_destination(in, &target)) {
        return DEST_INVALID;
    }
    if (!target.is_name) {
        dest_normalize(&target.addr, &target.addr_len);
        if (!valid_address(view((const struct sockaddr *)&target.addr))) {
            return DEST_INVALID;
        }
    }
    *out = target;
    return DEST_OK;
}

enum dest_verdict dest_check_address(const struct sockaddr *a, const struct dest_listeners *l,
                                     bool allow_loopback) {
    static const uint8_t loopback_v6[16] = {[15] = 1};
    struct address_view candidate = view(a);
    if (!valid_address(candidate)) {
        return DEST_INVALID;
    }
    if (allow_loopback) {
        return DEST_OK;
    }
    if ((candidate.size == 4 && candidate.bytes[0] == 127) ||
        (candidate.size == 16 && memcmp(candidate.bytes, loopback_v6, 16) == 0)) {
        return DEST_DENIED;
    }
    for (size_t i = 0; i < l->n; i++) {
        const struct dest_listener *listener = &l->items[i];
        if (!listener->wildcard) {
            struct address_view endpoint = view((const struct sockaddr *)&listener->addr);
            if (candidate.port == endpoint.port && same_address(candidate, endpoint)) {
                return DEST_DENIED;
            }
        }
    }
    return DEST_OK;
}

bool dest_is_self(const struct sockaddr *local, const struct sockaddr *peer,
                  const struct dest_listeners *l) {
    struct address_view remote = view(peer);
    if (!same_address(view(local), remote)) {
        return false;
    }
    for (size_t i = 0; i < l->n; i++) {
        struct address_view endpoint = view((const struct sockaddr *)&l->items[i].addr);
        if (endpoint.size != 0 && endpoint.port == remote.port) {
            return true;
        }
    }
    return false;
}
