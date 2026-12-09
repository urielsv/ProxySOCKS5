#include "users.h"

#include <stdlib.h>
#include <string.h>

#include "secret.h"
#include "sha256.h"

struct users_entry {
    bool in_use;
    uint8_t name_len;
    uint8_t name[USERS_NAME_MAX];
    enum user_role role;
    uint8_t salt[SECRET_SALT_LEN];
    uint8_t digest[SHA256_DIGEST_LEN];
    struct access_session *sessions;
    uint32_t socks_open;
    uint64_t bytes_up, bytes_down, sessions_total;
};

struct users {
    struct secret *secret;
    size_t capacity, count, admin_count;
    struct users_entry dummy;
    struct users_entry entries[];
};

static void hash_password(const uint8_t salt[SECRET_SALT_LEN], const uint8_t *pass, size_t len,
                          uint8_t digest[SHA256_DIGEST_LEN]) {
    struct sha256 hash;
    sha256_init(&hash);
    sha256_update(&hash, salt, SECRET_SALT_LEN);
    sha256_update(&hash, pass, len);
    sha256_final(&hash, digest);
}

struct users *users_new(size_t capacity, struct secret *secret) {
    if (capacity == 0 || capacity > USERS_CAPACITY_MAX || secret == NULL) {
        return NULL;
    }
    struct users *u = calloc(1, sizeof(*u) + capacity * sizeof(u->entries[0]));
    if (u != NULL) {
        u->secret = secret;
        u->capacity = capacity;
        secret_salt(secret, u->dummy.salt);
        secret_salt(secret, u->dummy.digest);
        secret_salt(secret, u->dummy.digest + SECRET_SALT_LEN);
    }
    return u;
}

void users_free(struct users *u) {
    if (u != NULL) {
        for (size_t i = 0; i < u->capacity; ++i) {
            while (u->entries[i].sessions != NULL) {
                users_detach(u, u->entries[i].sessions);
            }
        }
        secret_wipe(u, sizeof(*u) + u->capacity * sizeof(u->entries[0]));
        free(u);
    }
}

bool users_valid_name(const uint8_t *name, size_t len) {
    if (name == NULL || len == 0 || len > USERS_NAME_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (name[i] < 0x21 || name[i] > 0x7e || name[i] == ':') {
            return false;
        }
    }
    return true;
}

bool users_valid_password(const uint8_t *pass, size_t len) {
    if (pass == NULL || len == 0 || len > USERS_PASS_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (pass[i] == '\0' || pass[i] == '\r' || pass[i] == '\n') {
            return false;
        }
    }
    return true;
}

const char *users_role_name(enum user_role role) {
    switch (role) {
    case USER_ROLE_USER:
        return "user";
    case USER_ROLE_ADMIN:
        return "admin";
    }
    return NULL;
}

bool users_parse_role(const char *text, size_t len, enum user_role *out) {
    if (text == NULL || out == NULL) {
        return false;
    }
    if (len == 4 && memcmp(text, "user", len) == 0) {
        *out = USER_ROLE_USER;
        return true;
    }
    if (len == 5 && memcmp(text, "admin", len) == 0) {
        *out = USER_ROLE_ADMIN;
        return true;
    }
    return false;
}

static struct users_entry *find_user(struct users *u, const uint8_t *name, size_t len) {
    struct users_entry *match = NULL;
    /* Authentication scans the same slots for known and unknown names. */
    for (size_t i = 0; i < u->capacity; ++i) {
        struct users_entry *entry = &u->entries[i];
        if (entry->in_use && entry->name_len == len && secret_equal(entry->name, name, len)) {
            match = entry;
        }
    }
    return match;
}

static void set_password(struct users *u, struct users_entry *entry, const uint8_t *pass,
                         size_t len) {
    secret_salt(u->secret, entry->salt);
    hash_password(entry->salt, pass, len, entry->digest);
}

enum users_result users_add(struct users *u, const uint8_t *name, size_t name_len,
                            const uint8_t *pass, size_t pass_len, enum user_role role) {
    if (!users_valid_name(name, name_len) || !users_valid_password(pass, pass_len) ||
        users_role_name(role) == NULL) {
        return USERS_INVALID;
    }
    if (find_user(u, name, name_len) != NULL) {
        return USERS_EXISTS;
    }
    if (u->count == u->capacity) {
        return USERS_LIMIT;
    }
    struct users_entry *entry = u->entries;
    while (entry->in_use) {
        ++entry;
    }
    memcpy(entry->name, name, name_len);
    entry->name_len = (uint8_t)name_len;
    entry->role = role;
    set_password(u, entry, pass, pass_len);
    entry->in_use = true;
    ++u->count;
    u->admin_count += role == USER_ROLE_ADMIN;
    return USERS_OK;
}

enum users_result users_delete(struct users *u, const uint8_t *name, size_t name_len,
                               const uint8_t *actor, size_t actor_len, bool keep_socks_sessions,
                               size_t *revoked) {
    if (revoked != NULL) {
        *revoked = 0;
    }
    if (!users_valid_name(name, name_len)) {
        return USERS_INVALID;
    }
    struct users_entry *entry = find_user(u, name, name_len);
    if (entry == NULL) {
        return USERS_NOTFOUND;
    }
    if ((entry->role == USER_ROLE_ADMIN && u->admin_count == 1) ||
        (actor != NULL && actor_len == name_len && memcmp(name, actor, name_len) == 0)) {
        return USERS_DENIED;
    }
    size_t count = 0;
    while (entry->sessions != NULL) {
        struct access_session *session = entry->sessions;
        users_detach(u, session);
        if (!keep_socks_sessions || session->kind == ACCESS_SESSION_MGMT) {
            session->revoke(session);
            ++count;
        }
    }
    if (revoked != NULL) {
        *revoked = count;
    }
    u->admin_count -= entry->role == USER_ROLE_ADMIN;
    --u->count;
    secret_wipe(entry, sizeof(*entry));
    return USERS_OK;
}

enum users_result users_set_password(struct users *u, const uint8_t *name, size_t name_len,
                                     const uint8_t *pass, size_t pass_len) {
    if (!users_valid_name(name, name_len) || !users_valid_password(pass, pass_len)) {
        return USERS_INVALID;
    }
    struct users_entry *entry = find_user(u, name, name_len);
    if (entry == NULL) {
        return USERS_NOTFOUND;
    }
    set_password(u, entry, pass, pass_len);
    return USERS_OK;
}

enum users_result users_set_role(struct users *u, const uint8_t *name, size_t name_len,
                                 enum user_role role) {
    if (!users_valid_name(name, name_len) || users_role_name(role) == NULL) {
        return USERS_INVALID;
    }
    struct users_entry *entry = find_user(u, name, name_len);
    if (entry == NULL) {
        return USERS_NOTFOUND;
    }
    if (entry->role == role) {
        return USERS_OK;
    }
    if (role == USER_ROLE_USER) {
        if (u->admin_count == 1) {
            return USERS_DENIED;
        }
        --u->admin_count;
    } else {
        ++u->admin_count;
    }
    entry->role = role;
    if (role == USER_ROLE_USER) {
        struct access_session *session = entry->sessions;
        while (session != NULL) {
            // The callback may free the detached session.
            struct access_session *next = session->next;
            if (session->kind == ACCESS_SESSION_MGMT) {
                users_detach(u, session);
                session->revoke(session);
            }
            session = next;
        }
    }
    return USERS_OK;
}

struct users_entry *users_authenticate(struct users *u, const uint8_t *name, size_t name_len,
                                       const uint8_t *pass, size_t pass_len) {
    if (!users_valid_name(name, name_len) || !users_valid_password(pass, pass_len)) {
        return NULL;
    }
    struct users_entry *entry = find_user(u, name, name_len);
    const struct users_entry *candidate = entry == NULL ? &u->dummy : entry;
    uint8_t digest[SHA256_DIGEST_LEN];
    hash_password(candidate->salt, pass, pass_len, digest);
    bool matches = secret_equal(digest, candidate->digest, sizeof(digest));
    secret_wipe(digest, sizeof(digest));
    return matches ? entry : NULL;
}

enum user_role users_entry_role(const struct users_entry *entry) {
    return entry->role;
}

void users_attach(struct users *u, struct users_entry *entry, struct access_session *session) {
    (void)u;
    if (session->user != NULL) {
        return;
    }
    session->user = entry;
    session->prev = NULL;
    session->next = entry->sessions;
    if (entry->sessions != NULL) {
        entry->sessions->prev = session;
    }
    entry->sessions = session;
    if (session->kind == ACCESS_SESSION_SOCKS) {
        ++entry->socks_open;
        ++entry->sessions_total;
    }
}

void users_detach(struct users *u, struct access_session *session) {
    (void)u;
    struct users_entry *entry = session->user;
    if (entry == NULL) {
        return;
    }
    if (session->prev == NULL) {
        entry->sessions = session->next;
    } else {
        session->prev->next = session->next;
    }
    if (session->next != NULL) {
        session->next->prev = session->prev;
    }
    if (session->kind == ACCESS_SESSION_SOCKS) {
        --entry->socks_open;
    }
    session->user = NULL;
    session->prev = NULL;
    session->next = NULL;
}

void users_add_bytes(struct access_session *session, uint64_t up, uint64_t down) {
    if (session->user != NULL) {
        session->user->bytes_up += up;
        session->user->bytes_down += down;
    }
}

size_t users_count(const struct users *u) {
    return u->count;
}

static int compare_names(const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len) {
    size_t common = a_len < b_len ? a_len : b_len;
    int order = common == 0 ? 0 : memcmp(a, b, common);
    return order == 0 ? (int)a_len - (int)b_len : order;
}

bool users_next(const struct users *u, const uint8_t *after, size_t after_len,
                struct users_info *out) {
    if (after_len > USERS_NAME_MAX || (after_len != 0 && after == NULL)) {
        return false;
    }
    const struct users_entry *next = NULL;
    for (size_t i = 0; i < u->capacity; ++i) {
        const struct users_entry *entry = &u->entries[i];
        if (entry->in_use && compare_names(entry->name, entry->name_len, after, after_len) > 0 &&
            (next == NULL ||
             compare_names(entry->name, entry->name_len, next->name, next->name_len) < 0)) {
            next = entry;
        }
    }
    if (next == NULL) {
        return false;
    }
    *out = (struct users_info){
        .name_len = next->name_len,
        .role = next->role,
        .open_sessions = next->socks_open,
        .bytes_up = next->bytes_up,
        .bytes_down = next->bytes_down,
        .sessions_total = next->sessions_total,
    };
    memcpy(out->name, next->name, next->name_len);
    return true;
}
