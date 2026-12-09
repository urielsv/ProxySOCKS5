#include "server/access/sha256.h"
#include "support/test_main.h"

#include <string.h>

static void check_digest(const uint8_t digest[SHA256_DIGEST_LEN], const char *expected) {
    static const char hex[] = "0123456789abcdef";
    char actual[2 * SHA256_DIGEST_LEN + 1];
    for (size_t i = 0; i < SHA256_DIGEST_LEN; i++) {
        actual[2 * i] = hex[digest[i] >> 4];
        actual[2 * i + 1] = hex[digest[i] & 15];
    }
    actual[sizeof(actual) - 1] = 0;
    ck_assert_str_eq(actual, expected);
}

static void verify(const void *data, size_t len, const char *expected) {
    const uint8_t *bytes = data;
    struct sha256 ctx;
    uint8_t digest[SHA256_DIGEST_LEN];

    sha256_digest(data, len, digest);
    check_digest(digest, expected);

    for (size_t split = 0; len <= 112 && split <= len; split++) {
        sha256_init(&ctx);
        sha256_update(&ctx, bytes, split);
        sha256_update(&ctx, bytes + split, len - split);
        sha256_final(&ctx, digest);
        check_digest(digest, expected);
    }
    sha256_init(&ctx);
    for (size_t i = 0; i < len; i++) {
        sha256_update(&ctx, bytes + i, 1);
    }
    sha256_final(&ctx, digest);
    check_digest(digest, expected);

    uint32_t rng = 1;
    sha256_init(&ctx);
    for (size_t offset = 0; offset < len;) {
        rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
        size_t chunk = 1 + (rng >> 24);
        if (chunk > len - offset) {
            chunk = len - offset;
        }
        sha256_update(&ctx, bytes + offset, chunk);
        offset += chunk;
    }
    sha256_final(&ctx, digest);
    check_digest(digest, expected);

    const unsigned char *context = (const unsigned char *)&ctx;
    for (size_t i = 0; i < sizeof(ctx); i++) {
        ck_assert_uint_eq(context[i], 0);
    }
}

/* NFR-011, C-003 */
START_TEST(standard_vectors) {
    verify("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    verify("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    verify("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56,
           "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    verify("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
           "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
           112, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
    static uint8_t million[1000000];
    memset(million, 'a', sizeof(million));
    verify(million, sizeof(million),
           "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}
END_TEST

/* NFR-011 */
START_TEST(padding_boundaries) {
    uint8_t data[65];
    memset(data, 'a', sizeof(data));
    verify(data, 55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    verify(data, 56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
    verify(data, 63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34");
    verify(data, 64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
    verify(data, 65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0");
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("sha256");
    TCase *vectors = tcase_create("vectors");
    tcase_add_test(vectors, standard_vectors);
    tcase_add_test(vectors, padding_boundaries);
    suite_add_tcase(suite, vectors);
    return suite;
}
