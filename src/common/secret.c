#include "secret.h"

void secret_wipe(void *p, size_t len) {
    volatile unsigned char *bytes = p;
    for (size_t i = 0; i < len; i++) {
        bytes[i] = 0;
    }
}
