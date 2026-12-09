#ifndef PROXYSOCKS5_SOCKS5_HELLO_H
#define PROXYSOCKS5_SOCKS5_HELLO_H

#include "common/buffer.h"
#include <stdbool.h>
#include <stdint.h>

#define HELLO_METHOD_NOAUTH   0x00
#define HELLO_METHOD_USERPASS 0x02
#define HELLO_METHOD_NONE     0xFF

enum hello_state { HELLO_VERSION, HELLO_NMETHODS, HELLO_METHODS, HELLO_DONE, HELLO_ERROR };

struct hello_parser {
    enum hello_state state;
    uint8_t remaining; /* methods still to read */
    bool offers_noauth, offers_userpass;
    bool started; /* at least one byte fed */
};

void hello_parser_init(struct hello_parser *p);
enum hello_state hello_parser_feed(struct hello_parser *p, uint8_t b);
enum hello_state hello_consume(struct hello_parser *p,
                               buffer *in); /* stops after DONE or ERROR; the rest stays in `in` */
bool hello_is_done(enum hello_state st);    /* DONE or ERROR */
uint8_t hello_select(const struct hello_parser *p, bool noauth_enabled);
bool hello_marshal(buffer *out, uint8_t method); /* false, unchanged, without 2 free bytes */

#endif
