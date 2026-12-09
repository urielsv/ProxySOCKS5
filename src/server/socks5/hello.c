#include "hello.h"

void hello_parser_init(struct hello_parser *p) {
    *p = (struct hello_parser){.state = HELLO_VERSION};
}

enum hello_state hello_parser_feed(struct hello_parser *p, uint8_t b) {
    p->started = true;
    switch (p->state) {
    case HELLO_VERSION:
        p->state = b == 5 ? HELLO_NMETHODS : HELLO_ERROR;
        break;
    case HELLO_NMETHODS:
        p->remaining = b;
        p->state = b == 0 ? HELLO_DONE : HELLO_METHODS;
        break;
    case HELLO_METHODS:
        p->offers_noauth |= b == HELLO_METHOD_NOAUTH;
        p->offers_userpass |= b == HELLO_METHOD_USERPASS;
        if (--p->remaining == 0) {
            p->state = HELLO_DONE;
        }
        break;
    case HELLO_DONE:
    case HELLO_ERROR:
        break;
    }
    return p->state;
}

enum hello_state hello_consume(struct hello_parser *p, buffer *in) {
    uint8_t byte;
    while (!hello_is_done(p->state) && buffer_read(in, &byte)) {
        hello_parser_feed(p, byte);
    }
    return p->state;
}

bool hello_is_done(enum hello_state st) {
    return st == HELLO_DONE || st == HELLO_ERROR;
}

uint8_t hello_select(const struct hello_parser *p, bool noauth_enabled) {
    if (p->state != HELLO_DONE) {
        return HELLO_METHOD_NONE;
    }
    if (p->offers_userpass) {
        return HELLO_METHOD_USERPASS;
    }
    if (p->offers_noauth && noauth_enabled) {
        return HELLO_METHOD_NOAUTH;
    }
    return HELLO_METHOD_NONE;
}

bool hello_marshal(buffer *out, uint8_t method) {
    size_t available;
    uint8_t *write = buffer_write_ptr(out, &available);
    if (available < 2) {
        return false;
    }
    write[0] = 5;
    write[1] = method;
    return buffer_write_adv(out, 2);
}
