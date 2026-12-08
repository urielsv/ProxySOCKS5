/* Derived from reference/course-material/parches/0003-buffer.c-buffer-con-acceso-directo.patch
 * by Juan F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "common/buffer.h"

#include <string.h>

bool buffer_init(buffer *b, size_t n, uint8_t *data) {
    if (data == NULL || n == 0 || n > PTRDIFF_MAX) {
        *b = (buffer){0};
        return false;
    }
    *b = (buffer){.data = data, .limit = data + n, .read = data, .write = data};
    return true;
}

uint8_t *buffer_write_ptr(buffer *b, size_t *nbyte) {
    *nbyte = b->data == NULL ? 0 : (size_t)(b->limit - b->write);
    return b->write;
}

uint8_t *buffer_read_ptr(buffer *b, size_t *nbyte) {
    *nbyte = b->data == NULL ? 0 : (size_t)(b->write - b->read);
    return b->read;
}

bool buffer_write_adv(buffer *b, size_t n) {
    size_t available;
    uint8_t *write = buffer_write_ptr(b, &available);
    if (write == NULL || n > available) {
        return false;
    }
    b->write = write + n;
    return true;
}

bool buffer_read_adv(buffer *b, size_t n) {
    size_t available;
    uint8_t *read = buffer_read_ptr(b, &available);
    if (read == NULL || n > available) {
        return false;
    }
    if (n == available) {
        buffer_reset(b);
    } else {
        b->read = read + n;
    }
    return true;
}

bool buffer_read(buffer *b, uint8_t *out) {
    if (!buffer_can_read(b)) {
        return false;
    }
    *out = *b->read;
    return buffer_read_adv(b, 1);
}

bool buffer_write(buffer *b, uint8_t c) {
    if (!buffer_can_write(b)) {
        return false;
    }
    *b->write++ = c;
    return true;
}

void buffer_compact(buffer *b) {
    if (b->read != b->data) {
        size_t unread = (size_t)(b->write - b->read);
        memmove(b->data, b->read, unread);
        b->read = b->data;
        b->write = b->data + unread;
    }
}

void buffer_reset(buffer *b) {
    b->read = b->data;
    b->write = b->data;
}

bool buffer_can_read(const buffer *b) {
    return b->read != b->write;
}

bool buffer_can_write(const buffer *b) {
    return b->write != b->limit;
}
