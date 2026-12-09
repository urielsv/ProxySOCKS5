#include "request.h"

#include <netinet/in.h>
#include <string.h>

void request_parser_init(struct request_parser *p) {
    *p = (struct request_parser){.state = REQUEST_VERSION};
}

enum request_state request_parser_feed(struct request_parser *p, uint8_t b) {
    switch (p->state) {
    case REQUEST_VERSION:
        p->state = b == 5 ? REQUEST_CMD : REQUEST_ERROR_VERSION;
        break;
    case REQUEST_CMD:
        p->cmd = b;
        p->state = REQUEST_RSV;
        break;
    case REQUEST_RSV:
        p->state = b == 0 ? REQUEST_ATYP : REQUEST_ERROR_RSV;
        break;
    case REQUEST_ATYP:
        p->dest.atyp = b;
        switch (b) {
        case REQUEST_ATYP_IPV4:
            p->dest.len = 4;
            p->state = REQUEST_ADDR;
            break;
        case REQUEST_ATYP_IPV6:
            p->dest.len = 16;
            p->state = REQUEST_ADDR;
            break;
        case REQUEST_ATYP_DOMAIN:
            p->state = REQUEST_DOMAIN_LEN;
            break;
        default:
            p->state = REQUEST_ERROR_ATYP;
            break;
        }
        break;
    case REQUEST_DOMAIN_LEN:
        p->dest.len = b;
        p->state = b == 0 ? REQUEST_PORT : REQUEST_ADDR;
        break;
    case REQUEST_ADDR:
        p->dest.addr[p->filled++] = b;
        if (p->filled == p->dest.len) {
            p->filled = 0;
            p->state = REQUEST_PORT;
        }
        break;
    case REQUEST_PORT:
        p->dest.port = (uint16_t)((p->dest.port << 8) | b);
        if (++p->filled == 2) {
            p->state = REQUEST_DONE;
        }
        break;
    case REQUEST_DONE:
    case REQUEST_ERROR_VERSION:
    case REQUEST_ERROR_RSV:
    case REQUEST_ERROR_ATYP:
        break;
    }
    return p->state;
}

enum request_state request_consume(struct request_parser *p, buffer *in) {
    uint8_t b;
    while (!request_is_done(p->state) && buffer_read(in, &b)) {
        request_parser_feed(p, b);
    }
    return p->state;
}

bool request_is_done(enum request_state st) {
    return st >= REQUEST_DONE && st <= REQUEST_ERROR_ATYP;
}

enum socks5_reply request_error_reply(enum request_state st) {
    switch (st) {
    case REQUEST_DONE:
        return SOCKS5_REPLY_SUCCEEDED;
    case REQUEST_ERROR_ATYP:
        return SOCKS5_REPLY_ATYP_NOT_SUPPORTED;
    default:
        return SOCKS5_REPLY_GENERAL_FAILURE;
    }
}

bool request_marshal_reply(buffer *out, enum socks5_reply rep, const struct sockaddr *bnd) {
    uint8_t reply[22] = {5, (uint8_t)rep, 0, REQUEST_ATYP_IPV4};
    size_t addr_len = 4;
    uint16_t port = 0;
    const void *addr = NULL;

    if (bnd != NULL) {
        switch (bnd->sa_family) {
        case AF_INET: {
            const struct sockaddr_in *v4 = (const struct sockaddr_in *)bnd;
            addr = &v4->sin_addr;
            port = v4->sin_port;
            break;
        }
        case AF_INET6: {
            const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)bnd;
            port = v6->sin6_port;
            if (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr)) {
                addr = v6->sin6_addr.s6_addr + 12;
            } else {
                addr = &v6->sin6_addr;
                addr_len = 16;
                reply[3] = REQUEST_ATYP_IPV6;
            }
            break;
        }
        default:
            return false;
        }
    }

    size_t available;
    uint8_t *write = buffer_write_ptr(out, &available);
    size_t len = 4 + addr_len + sizeof(port);
    if (available < len) {
        return false;
    }
    if (addr != NULL) {
        memcpy(reply + 4, addr, addr_len);
    }
    memcpy(reply + 4 + addr_len, &port, sizeof(port));
    memcpy(write, reply, len);
    return buffer_write_adv(out, len);
}
