/* Derived from reference/course-material/parches/0003-buffer.c-buffer-con-acceso-directo.patch
 * by Juan F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_COMMON_BUFFER_H
#define PROXYSOCKS5_COMMON_BUFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct buffer {
    uint8_t *data, *limit, *read, *write;
} buffer;

/* The caller owns storage. Invalid storage leaves all pointers NULL. */
bool buffer_init(buffer *b, size_t n, uint8_t *data);

/* Spans are contiguous. Space before read is reclaimed by compaction or draining. */
/* Full gives *nbyte == 0: drop OP_READ, since recv into 0 bytes returns 0 and looks like EOF. */
uint8_t *buffer_write_ptr(buffer *b, size_t *nbyte);
uint8_t *buffer_read_ptr(buffer *b, size_t *nbyte);

/* An advance past the corresponding span fails without changing the buffer. */
bool buffer_write_adv(buffer *b, size_t n);
bool buffer_read_adv(buffer *b, size_t n);
bool buffer_read(buffer *b, uint8_t *out);
bool buffer_write(buffer *b, uint8_t c);
void buffer_compact(buffer *b);
void buffer_reset(buffer *b);
bool buffer_can_read(const buffer *b);
bool buffer_can_write(const buffer *b);

#endif
