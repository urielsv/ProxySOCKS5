#ifndef PROXYSOCKS5_SOCKS5_AUTH_H
#define PROXYSOCKS5_SOCKS5_AUTH_H

#include "common/buffer.h"

#define AUTH_FIELD_MAX   255
#define AUTH_STATUS_OK   0x00
#define AUTH_STATUS_FAIL 0x01

enum auth_state {
    AUTH_VERSION,
    AUTH_ULEN,
    AUTH_UNAME,
    AUTH_PLEN,
    AUTH_PASSWD,
    AUTH_DONE,
    AUTH_ERROR
};

struct auth_parser {
    enum auth_state state;
    uint8_t ulen, plen, filled;
    uint8_t uname[AUTH_FIELD_MAX];
    uint8_t passwd[AUTH_FIELD_MAX];
};

void auth_parser_init(struct auth_parser *p);
enum auth_state auth_parser_feed(struct auth_parser *p, uint8_t b);
/* Erases consumed password bytes in the input buffer. */
enum auth_state auth_consume(struct auth_parser *p, buffer *in);
bool auth_is_done(enum auth_state st);
/* Erase the password and terminate an incomplete frame. */
void auth_parser_wipe(struct auth_parser *p);
bool auth_marshal(buffer *out, uint8_t status); /* writes 01 <status> */

#endif
