#include "relay.h"

#include <errno.h>
#include <sys/socket.h>

#include "common/netutil.h"

void relay_init(struct relay *r, int client_fd, int dest_fd, buffer *c2d, buffer *d2c,
                const struct dissector *d, void *dstate, struct credential_sink *sink) {
    *r = (struct relay){
        .client = {.fd = client_fd, .in = c2d},
        .dest = {.fd = dest_fd, .in = d2c},
        .dissector = d,
        .dissector_state = dstate,
        .sink = sink,
    };
}

static bool temporary_error(int error) {
    return error == EAGAIN || error == EWOULDBLOCK || error == EINTR;
}

static enum relay_status finish_direction(const struct relay *r, const struct relay_side *source,
                                          struct relay_side *target) {
    if (source->read_closed && !buffer_can_read(source->in) && !target->write_closed) {
        if (shutdown(target->fd, SHUT_WR) < 0 && errno != ENOTCONN) {
            return RELAY_ERROR;
        }
        target->write_closed = true;
    }
    return r->client.read_closed && r->client.write_closed && r->dest.read_closed &&
                   r->dest.write_closed
               ? RELAY_DONE
               : RELAY_OK;
}

enum relay_status relay_on_readable(struct relay *r, int fd, size_t *moved) {
    *moved = 0;
    if (fd != r->client.fd && fd != r->dest.fd) {
        return RELAY_ERROR;
    }
    bool from_client = fd == r->client.fd;
    struct relay_side *source = from_client ? &r->client : &r->dest;
    struct relay_side *target = from_client ? &r->dest : &r->client;
    if (source->read_closed) {
        return finish_direction(r, source, target);
    }

    size_t available;
    uint8_t *write = buffer_write_ptr(source->in, &available);
    if (available == 0) {
        return RELAY_OK;
    }
    ssize_t count = recv(fd, write, available, 0);
    if (count < 0) {
        return temporary_error(errno) ? RELAY_OK : RELAY_ERROR;
    }
    if (count == 0) {
        source->read_closed = true;
        return finish_direction(r, source, target);
    }

    if (r->dissector != NULL) {
        enum relay_dir direction = from_client ? RELAY_CLIENT_TO_DEST : RELAY_DEST_TO_CLIENT;
        r->dissector->feed(r->dissector_state, direction, write, (size_t)count, r->sink);
    }
    if (!buffer_write_adv(source->in, (size_t)count)) {
        return RELAY_ERROR;
    }
    *moved = (size_t)count;
    return RELAY_OK;
}

enum relay_status relay_on_writable(struct relay *r, int fd, size_t *moved) {
    *moved = 0;
    if (fd != r->client.fd && fd != r->dest.fd) {
        return RELAY_ERROR;
    }
    bool to_client = fd == r->client.fd;
    struct relay_side *target = to_client ? &r->client : &r->dest;
    struct relay_side *source = to_client ? &r->dest : &r->client;

    size_t available;
    const uint8_t *read = buffer_read_ptr(source->in, &available);
    if (available == 0) {
        return finish_direction(r, source, target);
    }
    ssize_t count = send(fd, read, available, NETUTIL_SEND_FLAGS);
    if (count < 0) {
        return temporary_error(errno) ? RELAY_OK : RELAY_ERROR;
    }
    if (count > 0) {
        if (!buffer_read_adv(source->in, (size_t)count)) {
            return RELAY_ERROR;
        }
        buffer_compact(source->in);
        *moved = (size_t)count;
        uint64_t *bytes = to_client ? &r->bytes_down : &r->bytes_up;
        *bytes += (uint64_t)count;
    }
    return finish_direction(r, source, target);
}

static fd_interest interest(const struct relay_side *side, const struct relay_side *other) {
    fd_interest result = OP_NOOP;
    if (!side->read_closed && buffer_can_write(side->in)) {
        result |= OP_READ;
    }
    if (!side->write_closed && buffer_can_read(other->in)) {
        result |= OP_WRITE;
    }
    return result;
}

void relay_interest(const struct relay *r, fd_interest *client, fd_interest *dest) {
    *client = interest(&r->client, &r->dest);
    *dest = interest(&r->dest, &r->client);
}
