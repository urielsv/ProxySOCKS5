#ifndef PROXYSOCKS5_SERVER_ACCESS_SEED_H
#define PROXYSOCKS5_SERVER_ACCESS_SEED_H

#include <stdbool.h>
#include <stddef.h>

#include "users.h"

struct access;

struct seed_user {
    char *spec; /* Writable name:password, usually from argv. */
    enum user_role role;
};

struct seed_config {
    struct seed_user *users;
    size_t user_count;
    bool dissectors_enabled;
};

enum seed_error_kind { SEED_NO_COLON, SEED_BAD_NAME, SEED_BAD_PASSWORD, SEED_DUPLICATE, SEED_FULL };

struct seed_error {
    enum seed_error_kind kind;
    size_t index;
    char name[USERS_NAME_MAX + 1];
};

/* Stop at the first error. Successfully added users stay in the store. */
int seed_apply(struct access *a, const struct seed_config *cfg, struct seed_error *err);

#endif
