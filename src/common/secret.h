#ifndef PROXYSOCKS5_COMMON_SECRET_H
#define PROXYSOCKS5_COMMON_SECRET_H

#include <stddef.h>

/* Overwrite bytes through volatile storage so optimization preserves the writes. */
void secret_wipe(void *p, size_t len);

#endif
