#include "dissect.h"

static const struct dissector *const registry[] = {NULL};

const struct dissector *dissect_find(const struct sockaddr *dest) {
    for (size_t i = 0; registry[i] != NULL; i++) {
        if (registry[i]->matches(dest)) {
            return registry[i];
        }
    }
    return NULL;
}
