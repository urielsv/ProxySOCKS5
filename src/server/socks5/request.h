#ifndef PROXYSOCKS5_SOCKS5_REQUEST_H
#define PROXYSOCKS5_SOCKS5_REQUEST_H

#include "common/buffer.h"

#include <sys/socket.h>

enum socks5_reply {
    SOCKS5_REPLY_SUCCEEDED = 0x00,
    SOCKS5_REPLY_GENERAL_FAILURE = 0x01,
    SOCKS5_REPLY_NOT_ALLOWED = 0x02,
    SOCKS5_REPLY_NETWORK_UNREACHABLE = 0x03,
    SOCKS5_REPLY_HOST_UNREACHABLE = 0x04,
    SOCKS5_REPLY_CONNECTION_REFUSED = 0x05,
    SOCKS5_REPLY_TTL_EXPIRED = 0x06,
    SOCKS5_REPLY_COMMAND_NOT_SUPPORTED = 0x07,
    SOCKS5_REPLY_ATYP_NOT_SUPPORTED = 0x08,
};
enum request_cmd {
    REQUEST_CMD_CONNECT = 0x01,
    REQUEST_CMD_BIND = 0x02,
    REQUEST_CMD_UDP_ASSOCIATE = 0x03
};
enum request_atyp {
    REQUEST_ATYP_IPV4 = 0x01,
    REQUEST_ATYP_DOMAIN = 0x03,
    REQUEST_ATYP_IPV6 = 0x04
};

enum request_state {
    REQUEST_VERSION,
    REQUEST_CMD,
    REQUEST_RSV,
    REQUEST_ATYP,
    REQUEST_DOMAIN_LEN,
    REQUEST_ADDR,
    REQUEST_PORT,
    REQUEST_DONE,
    REQUEST_ERROR_VERSION,
    REQUEST_ERROR_RSV,
    REQUEST_ERROR_ATYP,
};

struct request_dest {
    uint8_t atyp;
    uint8_t len;       /* 4, 16, or the name length 0..255 */
    uint8_t addr[255]; /* raw bytes as received, no NUL */
    uint16_t port;     /* host order */
};

struct request_parser {
    enum request_state state;
    uint8_t cmd;
    uint8_t filled;
    struct request_dest dest;
};

void request_parser_init(struct request_parser *p);
enum request_state request_parser_feed(struct request_parser *p, uint8_t b);
enum request_state request_consume(struct request_parser *p, buffer *in);
bool request_is_done(enum request_state st); /* DONE or ERROR_* */
enum socks5_reply
request_error_reply(enum request_state st); /* ERROR_ATYP → 0x08; any other non-DONE state → 0x01 */
bool request_marshal_reply(buffer *out, enum socks5_reply rep, const struct sockaddr *bnd);

#endif
