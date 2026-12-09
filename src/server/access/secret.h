#ifndef SECRET_H
#define SECRET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SECRET_SEED_LEN 32
#define SECRET_SALT_LEN 16

struct secret {
    uint8_t seed[SECRET_SEED_LEN];
    uint64_t counter;
};

int secret_init(struct secret *s);
int secret_init_from(struct secret *s, const char *path);
void secret_salt(struct secret *s, uint8_t out[SECRET_SALT_LEN]);
bool secret_equal(const void *a, const void *b, size_t len);
void secret_wipe(void *p, size_t len);
void secret_destroy(struct secret *s);

#endif
