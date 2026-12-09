#include "server/access/secret.h"
#include "support/test_main.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int next_fd(void) {
    int fd = open("/dev/null", O_RDONLY);
    ck_assert_int_ge(fd, 0);
    ck_assert_int_eq(close(fd), 0);
    return fd;
}

/* NFR-011 */
START_TEST(init_failure) {
    char path[] = "/tmp/proxysocks5-secret-XXXXXX";
    int fd = mkstemp(path);
    ck_assert_int_ge(fd, 0);
    ck_assert_int_eq(write(fd, "short seed", 10), 10);
    ck_assert_int_eq(close(fd), 0);

    struct secret secret;
    memset(&secret, 0xff, sizeof(secret));
    int free_fd = next_fd();
    int result = secret_init_from(&secret, path);
    int error = errno;
    ck_assert_int_eq(unlink(path), 0);
    ck_assert_int_eq(result, -1);
    ck_assert_int_eq(error, EIO);
    ck_assert_int_eq(next_fd(), free_fd);
    static const uint8_t zero[sizeof(secret)];
    ck_assert_int_eq(memcmp(&secret, zero, sizeof(secret)), 0);

    result = secret_init_from(&secret, path);
    error = errno;
    ck_assert_int_eq(result, -1);
    ck_assert_int_eq(error, ENOENT);
    ck_assert_int_eq(next_fd(), free_fd);
}
END_TEST

/* NFR-011 */
START_TEST(salts_use_the_seed_and_big_endian_counter) {
    char path[] = "/tmp/proxysocks5-secret-XXXXXX";
    int fd = mkstemp(path);
    ck_assert_int_ge(fd, 0);
    uint8_t seed[SECRET_SEED_LEN];
    memset(seed, 0x5a, sizeof(seed));
    ck_assert_int_eq(write(fd, seed, sizeof(seed)), sizeof(seed));
    ck_assert_int_eq(close(fd), 0);

    struct secret secret;
    int free_fd = next_fd();
    int result = secret_init_from(&secret, path);
    ck_assert_int_eq(unlink(path), 0);
    ck_assert_int_eq(result, 0);
    ck_assert_int_eq(next_fd(), free_fd);

    static const uint8_t expected[][SECRET_SALT_LEN] = {
        {0x7b, 0x8b, 0x05, 0xa3, 0x22, 0x3e, 0xb0, 0xde, 0xc2, 0xf6, 0x06, 0x52, 0xeb, 0x9e, 0x2b,
         0x54},
        {0x98, 0x3b, 0x14, 0x44, 0xd7, 0x0b, 0x76, 0x6c, 0x25, 0x5d, 0x0f, 0x30, 0x12, 0x90, 0x94,
         0x88},
    };
    uint8_t salt[SECRET_SALT_LEN];
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        secret_salt(&secret, salt);
        ck_assert_int_eq(memcmp(salt, expected[i], sizeof(salt)), 0);
    }
    secret_destroy(&secret);
    static const uint8_t zero[sizeof(secret)];
    ck_assert_int_eq(memcmp(&secret, zero, sizeof(secret)), 0);
}
END_TEST

/* NFR-011 */
START_TEST(equal_and_wipe_handle_secret_bytes) {
    uint8_t bytes[] = {1, 2, 3};
    const uint8_t same[] = {1, 2, 3};
    const uint8_t first[] = {0, 2, 3};
    const uint8_t last[] = {1, 2, 0};
    ck_assert(secret_equal(bytes, same, sizeof(bytes)));
    ck_assert(!secret_equal(bytes, first, sizeof(bytes)));
    ck_assert(!secret_equal(bytes, last, sizeof(bytes)));
    ck_assert(secret_equal(NULL, NULL, 0));

    secret_wipe(bytes, sizeof(bytes));
    const uint8_t zero[sizeof(bytes)] = {0};
    ck_assert_int_eq(memcmp(bytes, zero, sizeof(bytes)), 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("secret");
    TCase *handling = tcase_create("handling");
    tcase_add_test(handling, init_failure);
    tcase_add_test(handling, salts_use_the_seed_and_big_endian_counter);
    tcase_add_test(handling, equal_and_wipe_handle_secret_bytes);
    suite_add_tcase(suite, handling);
    return suite;
}
