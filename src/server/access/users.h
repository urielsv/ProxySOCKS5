#ifndef USERS_H
#define USERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct secret;
struct users;
struct users_entry;

#define USERS_NAME_MAX         255
#define USERS_PASS_MAX         255
#define USERS_CAPACITY_DEFAULT 256
#define USERS_CAPACITY_MAX     1000 /* one S5MP multi-line body (s5mp-v1 §2.1) */

enum user_role { USER_ROLE_USER, USER_ROLE_ADMIN };

enum users_result {
    USERS_OK,
    USERS_INVALID,
    USERS_EXISTS,
    USERS_NOTFOUND,
    USERS_DENIED,
    USERS_LIMIT,
};

enum access_session_kind { ACCESS_SESSION_SOCKS, ACCESS_SESSION_MGMT };

/* Embedded in each SOCKS session (0003) and management session (0005). */
struct access_session {
    enum access_session_kind kind;               /* set by the owner */
    void (*revoke)(struct access_session *self); /* set by the owner */
    struct users_entry *user;                    /* owned by users; NULL when detached */
    struct access_session *prev, *next;          /* owned by users */
};

struct users_info { /* a copy, safe to keep across loop iterations */
    uint8_t name[USERS_NAME_MAX];
    uint8_t name_len;
    enum user_role role;
    uint32_t open_sessions; /* SOCKS sessions only */
    uint64_t bytes_up, bytes_down, sessions_total;
};

struct users *users_new(size_t capacity, struct secret *secret);
void users_free(struct users *u); /* detaches every session without revoking */

bool users_valid_name(const uint8_t *name, size_t len);
bool users_valid_password(const uint8_t *pass, size_t len);
bool users_parse_role(const char *text, size_t len, enum user_role *out);
const char *users_role_name(enum user_role role); /* "user" or "admin" */

enum users_result users_add(struct users *u, const uint8_t *name, size_t name_len,
                            const uint8_t *pass, size_t pass_len, enum user_role role);
enum users_result users_delete(struct users *u, const uint8_t *name, size_t name_len,
                               const uint8_t *actor, size_t actor_len, bool keep_socks_sessions,
                               size_t *revoked);
enum users_result users_set_password(struct users *u, const uint8_t *name, size_t name_len,
                                     const uint8_t *pass, size_t pass_len);
enum users_result users_set_role(struct users *u, const uint8_t *name, size_t name_len,
                                 enum user_role role);

/* NULL on any failure. The pointer is valid until control returns to the selector. */
struct users_entry *users_authenticate(struct users *u, const uint8_t *name, size_t name_len,
                                       const uint8_t *pass, size_t pass_len);
enum user_role users_entry_role(const struct users_entry *e);

void users_attach(struct users *u, struct users_entry *e, struct access_session *s);
void users_detach(struct users *u, struct access_session *s); /* no-op when detached */
void users_add_bytes(struct access_session *s, uint64_t up, uint64_t down);

size_t users_count(const struct users *u);
/* Smallest user strictly after `after` in byte order (after_len 0 = first). false at the end. */
bool users_next(const struct users *u, const uint8_t *after, size_t after_len,
                struct users_info *out);

#endif
