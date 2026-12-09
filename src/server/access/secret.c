#include "secret.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "sha256.h"

int secret_init(struct secret *s) {
    return secret_init_from(s, "/dev/urandom");
}

int secret_init_from(struct secret *s, const char *path) {
    secret_destroy(s);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    int error = 0;
    size_t filled = 0;
    while (filled < sizeof(s->seed)) {
        ssize_t count = read(fd, s->seed + filled, sizeof(s->seed) - filled);
        if (count > 0) {
            filled += (size_t)count;
        } else if (count == 0) {
            error = EIO;
            break;
        } else if (errno != EINTR) {
            error = errno;
            break;
        }
    }
    if (close(fd) < 0 && error == 0) {
        error = errno;
    }
    if (error != 0) {
        secret_destroy(s);
        errno = error;
        return -1;
    }
    return 0;
}

void secret_salt(struct secret *s, uint8_t out[SECRET_SALT_LEN]) {
    uint64_t counter = s->counter++;
    uint8_t encoded[8];
    for (size_t i = 0; i < sizeof(encoded); i++) {
        encoded[sizeof(encoded) - 1 - i] = (uint8_t)(counter >> (8 * i));
    }

    struct sha256 ctx;
    uint8_t digest[SHA256_DIGEST_LEN];
    sha256_init(&ctx);
    sha256_update(&ctx, s->seed, sizeof(s->seed));
    sha256_update(&ctx, encoded, sizeof(encoded));
    sha256_final(&ctx, digest);
    memcpy(out, digest, SECRET_SALT_LEN);
    secret_wipe(digest, sizeof(digest));
}

bool secret_equal(const void *a, const void *b, size_t len) {
    const unsigned char *left = a;
    const unsigned char *right = b;
    volatile unsigned char difference = 0;

    for (size_t i = 0; i < len; i++) {
        difference |= left[i] ^ right[i];
    }
    return difference == 0;
}

void secret_wipe(void *p, size_t len) {
    volatile unsigned char *bytes = p;
    for (size_t i = 0; i < len; i++) {
        bytes[i] = 0;
    }
}

void secret_destroy(struct secret *s) {
    secret_wipe(s, sizeof(*s));
}
