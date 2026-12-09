#include <stdio.h>
#include <stdlib.h>

#include "access/secret.h"

int main(void) {
    struct secret secret;
    if (secret_init(&secret) < 0) {
        perror("socks5d: cannot initialize secret seed");
        return EXIT_FAILURE;
    }

    secret_destroy(&secret);
    return EXIT_SUCCESS;
}
