#ifndef PROXYSOCKS5_SOCKS5_RELAY_H
#define PROXYSOCKS5_SOCKS5_RELAY_H

#include "common/buffer.h"
#include "core/selector.h"
#include "server/dissect/dissect.h"

struct relay_side {
    int fd;
    buffer *in;        /* bytes read from this side, waiting for the other side */
    bool read_closed;  /* EOF read from this side */
    bool write_closed; /* shutdown(SHUT_WR) sent to this side */
};

struct relay {
    struct relay_side client, dest;
    const struct dissector *dissector;
    void *dissector_state;
    struct credential_sink *sink;
    uint64_t bytes_up, bytes_down; /* written to the destination / to the client */
};

enum relay_status { RELAY_OK, RELAY_DONE, RELAY_ERROR };

void relay_init(struct relay *r, int client_fd, int dest_fd, buffer *c2d, buffer *d2c,
                const struct dissector *d, void *dstate, struct credential_sink *sink);
enum relay_status relay_on_readable(struct relay *r, int fd, size_t *moved);
enum relay_status relay_on_writable(struct relay *r, int fd, size_t *moved);
void relay_interest(const struct relay *r, fd_interest *client, fd_interest *dest);

#endif
