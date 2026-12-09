#include "server/access/users.h"

#include <check.h>
#include <stdlib.h>
#include <string.h>

#include "server/access/secret.h"
#include "support/test_main.h"

#define BYTES(s) (const uint8_t *)(s), sizeof(s) - 1

/* FR-030, FR-033, NFR-011, NFR-013 */
START_TEST(store_validates_and_preserves_admin_access) {
    struct secret secret = {0};
    struct users *users = users_new(2, &secret);
    ck_assert_ptr_nonnull(users);
    ck_assert_int_eq(users_add(users, BYTES("a:a"), BYTES("p"), USER_ROLE_USER), USERS_INVALID);
    ck_assert_int_eq(users_add(users, BYTES("a"), BYTES("p\0"), USER_ROLE_USER), USERS_INVALID);
    ck_assert_int_eq(users_add(users, BYTES("a"), BYTES("p"), USER_ROLE_ADMIN), USERS_OK);
    ck_assert_int_eq(users_add(users, BYTES("aa"), BYTES("p"), USER_ROLE_USER), USERS_OK);
    ck_assert_int_eq(users_add(users, BYTES("a"), BYTES("p"), USER_ROLE_USER), USERS_EXISTS);
    ck_assert_int_eq(users_add(users, BYTES("A"), BYTES("p"), USER_ROLE_USER), USERS_LIMIT);
    ck_assert_int_eq(users_set_role(users, BYTES("a"), USER_ROLE_USER), USERS_DENIED);
    ck_assert_int_eq(users_delete(users, BYTES("a"), BYTES("aa"), false, NULL), USERS_DENIED);
    ck_assert_int_eq(users_set_role(users, BYTES("aa"), USER_ROLE_ADMIN), USERS_OK);
    ck_assert_int_eq(users_delete(users, BYTES("a"), BYTES("a"), false, NULL), USERS_DENIED);

    ck_assert_int_eq(users_set_password(users, BYTES("a"), BYTES("new")), USERS_OK);
    ck_assert_ptr_null(users_authenticate(users, BYTES("a"), BYTES("p")));
    ck_assert_ptr_null(users_authenticate(users, BYTES("A"), BYTES("new")));
    struct users_entry *entry = users_authenticate(users, BYTES("a"), BYTES("new"));
    ck_assert_ptr_nonnull(entry);
    ck_assert_int_eq(users_entry_role(entry), USER_ROLE_ADMIN);

    struct users_info row;
    ck_assert(users_next(users, NULL, 0, &row));
    ck_assert_uint_eq(row.name_len, 1);
    ck_assert_uint_eq(row.name[0], 'a');
    ck_assert(users_next(users, row.name, row.name_len, &row));
    ck_assert_uint_eq(row.name_len, 2);
    ck_assert_mem_eq(row.name, "aa", 2);
    ck_assert(!users_next(users, row.name, row.name_len, &row));

    ck_assert_int_eq(users_delete(users, BYTES("a"), BYTES("aa"), false, NULL), USERS_OK);
    ck_assert_uint_eq(users_count(users), 1);
    ck_assert_int_eq(users_set_password(users, BYTES("a"), BYTES("new")), USERS_NOTFOUND);
    users_free(users);
}
END_TEST

/* FR-030, NFR-011, NFR-013 */
START_TEST(credential_boundaries_and_role_tokens) {
    uint8_t name[USERS_NAME_MAX + 1];
    uint8_t password[USERS_PASS_MAX + 1];
    memset(name, '~', sizeof(name));
    memset(password, 0xff, sizeof(password));
    ck_assert(users_valid_name(name, USERS_NAME_MAX));
    ck_assert(!users_valid_name(name, sizeof(name)));
    ck_assert(!users_valid_name(name, 0));
    name[0] = 0x20;
    ck_assert(!users_valid_name(name, USERS_NAME_MAX));
    name[0] = 0x21;
    ck_assert(users_valid_password(password, USERS_PASS_MAX));
    ck_assert(!users_valid_password(password, sizeof(password)));
    ck_assert(!users_valid_password(password, 0));
    ck_assert(!users_valid_password(BYTES("a\rb")));
    ck_assert(!users_valid_password(BYTES("a\nb")));

    enum user_role role;
    ck_assert(users_parse_role("admin", 5, &role));
    ck_assert_int_eq(role, USER_ROLE_ADMIN);
    ck_assert_str_eq(users_role_name(role), "admin");
    ck_assert(!users_parse_role("ADMIN", 5, &role));
    ck_assert(users_parse_role("user", 4, &role));
    ck_assert_int_eq(role, USER_ROLE_USER);
    ck_assert_str_eq(users_role_name(role), "user");

    struct secret secret = {0};
    ck_assert_ptr_null(users_new(0, &secret));
    ck_assert_ptr_null(users_new(USERS_CAPACITY_MAX + 1, &secret));
    struct users *users = users_new(USERS_CAPACITY_DEFAULT, &secret);
    ck_assert_ptr_nonnull(users);
    ck_assert_int_eq(users_add(users, name, USERS_NAME_MAX, password, USERS_PASS_MAX, role),
                     USERS_OK);
    ck_assert_ptr_nonnull(
        users_authenticate(users, name, USERS_NAME_MAX, password, USERS_PASS_MAX));
    ck_assert_ptr_null(users_authenticate(users, name, sizeof(name), password, USERS_PASS_MAX));
    ck_assert_ptr_null(users_authenticate(users, name, USERS_NAME_MAX, password, sizeof(password)));
    users_free(users);
}
END_TEST

struct test_session {
    struct access_session session;
    struct users *users;
    size_t *revoked;
};

static void revoke_and_free(struct access_session *session) {
    struct test_session *owner = (struct test_session *)session;
    ck_assert_ptr_null(session->user);
    users_detach(owner->users, session);
    ++*owner->revoked;
    free(owner);
}

static void attach_revocable(struct users *users, struct users_entry *entry,
                             enum access_session_kind kind, size_t *revoked) {
    struct test_session *owner = calloc(1, sizeof(*owner));
    ck_assert_ptr_nonnull(owner);
    owner->session.kind = kind;
    owner->session.revoke = revoke_and_free;
    owner->users = users;
    owner->revoked = revoked;
    users_attach(users, entry, &owner->session);
}

/* FR-021, FR-032, FR-033, NFR-011, NFR-017 */
START_TEST(sessions_are_unlinked_before_revocation_and_stop_counting_on_delete) {
    struct secret secret = {0};
    struct users *users = users_new(2, &secret);
    ck_assert_ptr_nonnull(users);
    ck_assert_int_eq(users_add(users, BYTES("a"), BYTES("p"), USER_ROLE_ADMIN), USERS_OK);
    ck_assert_int_eq(users_add(users, BYTES("b"), BYTES("p"), USER_ROLE_ADMIN), USERS_OK);
    struct users_entry *entry = users_authenticate(users, BYTES("a"), BYTES("p"));
    ck_assert_ptr_nonnull(entry);

    size_t callbacks = 0;
    attach_revocable(users, entry, ACCESS_SESSION_MGMT, &callbacks);
    struct access_session socks = {.kind = ACCESS_SESSION_SOCKS};
    users_attach(users, entry, &socks);
    attach_revocable(users, entry, ACCESS_SESSION_MGMT, &callbacks);
    users_add_bytes(&socks, 17, 23);

    ck_assert_int_eq(users_set_role(users, BYTES("a"), USER_ROLE_USER), USERS_OK);
    ck_assert_uint_eq(callbacks, 2);
    struct users_info row;
    ck_assert(users_next(users, NULL, 0, &row));
    ck_assert_uint_eq(row.open_sessions, 1);
    ck_assert_uint_eq(row.sessions_total, 1);
    ck_assert_uint_eq(row.bytes_up, 17);
    ck_assert_uint_eq(row.bytes_down, 23);

    ck_assert_int_eq(users_set_role(users, BYTES("a"), USER_ROLE_ADMIN), USERS_OK);
    attach_revocable(users, entry, ACCESS_SESSION_MGMT, &callbacks);
    size_t revoked;
    ck_assert_int_eq(users_delete(users, BYTES("a"), BYTES("b"), true, &revoked), USERS_OK);
    ck_assert_uint_eq(revoked, 1);
    ck_assert_uint_eq(callbacks, 3);
    ck_assert_ptr_null(socks.user);
    ck_assert_int_eq(users_add(users, BYTES("a"), BYTES("p"), USER_ROLE_USER), USERS_OK);
    users_add_bytes(&socks, 19, 29);
    ck_assert(users_next(users, NULL, 0, &row));
    ck_assert_uint_eq(row.bytes_up, 0);
    ck_assert_uint_eq(row.bytes_down, 0);
    ck_assert_uint_eq(row.sessions_total, 0);

    entry = users_authenticate(users, BYTES("a"), BYTES("p"));
    ck_assert_ptr_nonnull(entry);
    attach_revocable(users, entry, ACCESS_SESSION_SOCKS, &callbacks);
    ck_assert_int_eq(users_delete(users, BYTES("a"), BYTES("b"), false, &revoked), USERS_OK);
    ck_assert_uint_eq(revoked, 1);
    ck_assert_uint_eq(callbacks, 4);

    entry = users_authenticate(users, BYTES("b"), BYTES("p"));
    ck_assert_ptr_nonnull(entry);
    users_attach(users, entry, &socks);
    users_detach(users, &socks);
    users_detach(users, &socks);
    ck_assert(users_next(users, NULL, 0, &row));
    ck_assert_uint_eq(row.open_sessions, 0);
    ck_assert_uint_eq(row.sessions_total, 1);
    users_attach(users, entry, &socks);
    users_free(users);
    ck_assert_ptr_null(socks.user);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("users");
    TCase *store = tcase_create("store");
    tcase_add_test(store, store_validates_and_preserves_admin_access);
    tcase_add_test(store, credential_boundaries_and_role_tokens);
    tcase_add_test(store, sessions_are_unlinked_before_revocation_and_stop_counting_on_delete);
    suite_add_tcase(suite, store);
    return suite;
}
