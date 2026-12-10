/* Derived from reference/course-material/parches/0003-buffer.c-buffer-con-acceso-directo.patch
 * by Juan F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "common/buffer.h"

#include "common/util.h"
#include "support/test_main.h"

#include <string.h>

/* NFR-003, NFR-007, NFR-016 */
START_TEST(advance_rejects_counts_past_the_available_span) {
    uint8_t storage[2];
    buffer b;
    size_t count;

    ck_assert(buffer_init(&b, sizeof storage, storage));
    ck_assert(!buffer_write_adv(&b, sizeof storage + 1));
    ck_assert(!buffer_write_adv(&b, SIZE_MAX));
    uint8_t *region = buffer_write_ptr(&b, &count);
    ck_assert_ptr_eq(region, storage);
    ck_assert_uint_eq(count, sizeof storage);

    ck_assert(buffer_write(&b, 'A'));
    ck_assert(!buffer_read_adv(&b, 2));
    ck_assert(!buffer_read_adv(&b, SIZE_MAX));
    region = buffer_read_ptr(&b, &count);
    ck_assert_ptr_eq(region, storage);
    ck_assert_uint_eq(count, 1);
    ck_assert_uint_eq(*region, 'A');
}
END_TEST

START_TEST(invalid_storage_clears_all_pointers) {
    uint8_t storage;
    buffer b;

    ck_assert(buffer_init(&b, 1, &storage));
    ck_assert(!buffer_init(&b, 1, NULL));
    ck_assert_ptr_null(b.data);
    ck_assert_ptr_null(b.limit);
    ck_assert_ptr_null(b.read);
    ck_assert_ptr_null(b.write);

    ck_assert(buffer_init(&b, 1, &storage));
    ck_assert(!buffer_init(&b, 0, &storage));
    ck_assert_ptr_null(b.data);
    ck_assert_ptr_null(b.limit);
    ck_assert_ptr_null(b.read);
    ck_assert_ptr_null(b.write);
}
END_TEST

/* NFR-003 criterion 4: the audit's NULL + 0 case must not do pointer arithmetic. */
START_TEST(null_storage_of_size_zero_is_rejected) {
    uint8_t storage;
    size_t count;
    buffer b;

    ck_assert(buffer_init(&b, 1, &storage));
    ck_assert(!buffer_init(&b, 0, NULL));
    ck_assert_ptr_null(b.data);
    ck_assert_ptr_null(b.limit);
    ck_assert_ptr_null(b.read);
    ck_assert_ptr_null(b.write);
    ck_assert_ptr_null(buffer_write_ptr(&b, &count));
    ck_assert_uint_eq(count, 0);
    ck_assert_ptr_null(buffer_read_ptr(&b, &count));
    ck_assert_uint_eq(count, 0);
    ck_assert(!buffer_can_write(&b));
    ck_assert(!buffer_can_read(&b));
    ck_assert(!buffer_write_adv(&b, 0));
    ck_assert(!buffer_read_adv(&b, 0));
    ck_assert(!buffer_write(&b, 0));
    ck_assert(!buffer_read(&b, &storage));
}
END_TEST

START_TEST(full_and_empty_are_distinct_from_a_zero_byte) {
    uint8_t storage;
    uint8_t out = 42;
    size_t count;
    buffer b;

    ck_assert(buffer_init(&b, 1, &storage));
    ck_assert(buffer_can_write(&b));
    ck_assert(!buffer_can_read(&b));
    ck_assert(!buffer_read(&b, &out));
    ck_assert_uint_eq(out, 42);
    ck_assert(buffer_write(&b, 0));
    ck_assert(!buffer_can_write(&b));
    ck_assert(!buffer_write(&b, 1));
    ck_assert(buffer_read(&b, &out));
    ck_assert_uint_eq(out, 0);
    uint8_t *region = buffer_read_ptr(&b, &count);
    ck_assert_ptr_eq(region, &storage);
    ck_assert_uint_eq(count, 0);
    region = buffer_write_ptr(&b, &count);
    ck_assert_ptr_eq(region, &storage);
    ck_assert_uint_eq(count, 1);
}
END_TEST

START_TEST(compaction_preserves_unread_bytes_and_reclaims_space) {
    static const struct {
        size_t written, consumed;
    } cases[] = {{0, 0}, {6, 0}, {6, 6}, {6, 5}, {4, 1}, {3, 3}};
    static const uint8_t payload[] = {0, 'O', 'L', 'A', 'X', 'Y'};
    uint8_t storage[sizeof payload];

    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        const size_t written = cases[i].written;
        const size_t consumed = cases[i].consumed;
        const size_t unread = written - consumed;
        size_t count;
        buffer b;

        ck_assert(buffer_init(&b, sizeof storage, storage));
        uint8_t *region = buffer_write_ptr(&b, &count);
        ck_assert_uint_eq(count, sizeof storage);
        memcpy(region, payload, written);
        ck_assert(buffer_write_adv(&b, written));
        ck_assert(buffer_read_adv(&b, consumed));

        region = buffer_write_ptr(&b, &count);
        ck_assert_ptr_eq(region, storage + (unread == 0 ? 0 : written));
        ck_assert_uint_eq(count, sizeof storage - (unread == 0 ? 0 : written));
        region = buffer_read_ptr(&b, &count);
        ck_assert_ptr_eq(region, storage + (unread == 0 ? 0 : consumed));
        ck_assert_uint_eq(count, unread);

        buffer_compact(&b);
        region = buffer_read_ptr(&b, &count);
        ck_assert_ptr_eq(region, storage);
        ck_assert_uint_eq(count, unread);
        ck_assert_int_eq(memcmp(region, payload + consumed, unread), 0);
        region = buffer_write_ptr(&b, &count);
        ck_assert_ptr_eq(region, storage + unread);
        ck_assert_uint_eq(count, sizeof storage - unread);
        ck_assert(buffer_read_adv(&b, unread));
    }
}
END_TEST

START_TEST(compaction_normalizes_an_empty_span_away_from_the_start) {
    uint8_t storage[6];
    const size_t offsets[] = {3, sizeof storage};

    /* Draining through the API already resets these valid empty spans. */
    for (size_t i = 0; i < ARRAY_LEN(offsets); i++) {
        buffer b = {.data = storage,
                    .limit = storage + sizeof storage,
                    .read = storage + offsets[i],
                    .write = storage + offsets[i]};
        size_t count;

        buffer_compact(&b);
        uint8_t *region = buffer_read_ptr(&b, &count);
        ck_assert_ptr_eq(region, storage);
        ck_assert_uint_eq(count, 0);
        region = buffer_write_ptr(&b, &count);
        ck_assert_ptr_eq(region, storage);
        ck_assert_uint_eq(count, sizeof storage);
    }
}
END_TEST

START_TEST(partial_reads_and_writes_resume_in_order) {
    uint8_t storage[6];
    uint8_t out;
    size_t count;
    buffer b;

    ck_assert(buffer_init(&b, sizeof storage, storage));
    uint8_t *region = buffer_write_ptr(&b, &count);
    ck_assert_uint_eq(count, 6);
    memcpy(region, "HOLA", 4);
    ck_assert(buffer_write_adv(&b, 4));
    for (size_t i = 0; i < 3; i++) {
        ck_assert(buffer_read(&b, &out));
        ck_assert_uint_eq(out, (uint8_t) "HOL"[i]);
    }
    region = buffer_write_ptr(&b, &count);
    ck_assert_uint_eq(count, 2);
    memcpy(region, " M", 2);
    ck_assert(buffer_write_adv(&b, 2));
    ck_assert(!buffer_can_write(&b));

    buffer_compact(&b);
    region = buffer_write_ptr(&b, &count);
    ck_assert_uint_eq(count, 3);
    memcpy(region, "UND", 3);
    ck_assert(buffer_write_adv(&b, 3));
    region = buffer_read_ptr(&b, &count);
    ck_assert_uint_eq(count, 6);
    ck_assert_int_eq(memcmp(region, "A MUND", 6), 0);
    ck_assert(buffer_read_adv(&b, count));
    region = buffer_write_ptr(&b, &count);
    ck_assert_ptr_eq(region, storage);
    ck_assert_uint_eq(count, 6);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("buffer");
    TCase *boundaries = tcase_create("boundaries");
    tcase_add_test(boundaries, advance_rejects_counts_past_the_available_span);
    tcase_add_test(boundaries, invalid_storage_clears_all_pointers);
    tcase_add_test(boundaries, null_storage_of_size_zero_is_rejected);
    tcase_add_test(boundaries, full_and_empty_are_distinct_from_a_zero_byte);
    tcase_add_test(boundaries, compaction_preserves_unread_bytes_and_reclaims_space);
    tcase_add_test(boundaries, compaction_normalizes_an_empty_span_away_from_the_start);
    tcase_add_test(boundaries, partial_reads_and_writes_resume_in_order);
    suite_add_tcase(suite, boundaries);
    return suite;
}
