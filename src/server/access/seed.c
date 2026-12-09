#include "seed.h"

#include <string.h>

#include "access.h"
#include "common/log.h"
#include "settings.h"

static int add_seed(struct users *users, const struct seed_user *seed, size_t index,
                    struct seed_error *err) {
    *err = (struct seed_error){.index = index};
    char *colon = strchr(seed->spec, ':');
    if (colon == NULL) {
        err->kind = SEED_NO_COLON;
        return -1;
    }

    const uint8_t *name = (const uint8_t *)seed->spec;
    size_t name_len = (size_t)(colon - seed->spec);
    uint8_t *pass = (uint8_t *)(colon + 1);
    size_t pass_len = strlen(colon + 1);
    bool valid_name = users_valid_name(name, name_len);
    enum users_result result = USERS_INVALID;
    if (valid_name) {
        memcpy(err->name, name, name_len);
        result = users_add(users, name, name_len, pass, pass_len, seed->role);
    }
    secret_wipe(pass, pass_len);

    switch (result) {
    case USERS_OK:
        return 0;
    case USERS_EXISTS:
        err->kind = SEED_DUPLICATE;
        break;
    case USERS_LIMIT:
        err->kind = SEED_FULL;
        break;
    default:
        err->kind = valid_name ? SEED_BAD_PASSWORD : SEED_BAD_NAME;
        break;
    }
    return -1;
}

static bool has_admin(const struct users *users) {
    struct users_info row = {0};
    while (users_next(users, row.name, row.name_len, &row)) {
        if (row.role == USER_ROLE_ADMIN) {
            return true;
        }
    }
    return false;
}

int seed_apply(struct access *a, const struct seed_config *cfg, struct seed_error *err) {
    for (size_t i = 0; i < cfg->user_count; ++i) {
        if (add_seed(a->users, &cfg->users[i], i, err) < 0) {
            return -1;
        }
    }
    if (users_count(a->users) == 0 && !settings_bool(a->settings, SETTING_NO_AUTH)) {
        log_emit_required_warning("no users configured; every SOCKS session will be rejected");
    }
    if (!has_admin(a->users)) {
        log_emit_required_warning("no admin configured; the management protocol cannot be used");
    }
    return 0;
}
