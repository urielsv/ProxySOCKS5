#include "auth.h"

#include "server/access/secret.h"

void auth_parser_init(struct auth_parser *p) {
    *p = (struct auth_parser){.state = AUTH_VERSION};
}

enum auth_state auth_parser_feed(struct auth_parser *p, uint8_t b) {
    switch (p->state) {
    case AUTH_VERSION:
        p->state = b == 1 ? AUTH_ULEN : AUTH_ERROR;
        break;
    case AUTH_ULEN:
        p->ulen = b;
        p->state = b == 0 ? AUTH_PLEN : AUTH_UNAME;
        break;
    case AUTH_UNAME:
        p->uname[p->filled++] = b;
        if (p->filled == p->ulen) {
            p->filled = 0;
            p->state = AUTH_PLEN;
        }
        break;
    case AUTH_PLEN:
        p->plen = b;
        p->state = b == 0 ? AUTH_DONE : AUTH_PASSWD;
        break;
    case AUTH_PASSWD:
        p->passwd[p->filled++] = b;
        if (p->filled == p->plen) {
            p->state = AUTH_DONE;
        }
        break;
    case AUTH_DONE:
    case AUTH_ERROR:
        break;
    }
    return p->state;
}

enum auth_state auth_consume(struct auth_parser *p, buffer *in) {
    while (!auth_is_done(p->state)) {
        size_t available;
        uint8_t *read = buffer_read_ptr(in, &available);
        if (available == 0) {
            break;
        }
        const uint8_t byte = *read;
        if (p->state == AUTH_PASSWD) {
            /* Advancing the buffer does not erase its backing storage. */
            secret_wipe(read, 1);
        }
        if (!buffer_read_adv(in, 1)) {
            break;
        }
        auth_parser_feed(p, byte);
    }
    return p->state;
}

bool auth_is_done(enum auth_state st) {
    return st == AUTH_DONE || st == AUTH_ERROR;
}

void auth_parser_wipe(struct auth_parser *p) {
    secret_wipe(p->passwd, sizeof(p->passwd));
    secret_wipe(&p->plen, sizeof(p->plen));
    if (!auth_is_done(p->state)) {
        p->state = AUTH_ERROR;
    }
}

bool auth_marshal(buffer *out, uint8_t status) {
    size_t available;
    uint8_t *write = buffer_write_ptr(out, &available);
    if (available < 2) {
        return false;
    }
    write[0] = 1;
    write[1] = status;
    return buffer_write_adv(out, 2);
}
