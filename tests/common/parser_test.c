/* Derived from
 * reference/course-material/parches/0005-parser.c-peque-o-motor-para-parsers-lexers.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "common/parser.h"

#include "common/util.h"
#include "support/test_main.h"

enum { EVENT_FOO = 1, EVENT_BAR, EVENT_END };
enum { CLASS_HIGH = PARSER_ANY << 1, CLASS_OTHER = PARSER_ANY << 2 };
enum { STATE_BODY, STATE_START };

static void emit_foo(struct parser_event *event, uint8_t byte) {
    event->type = EVENT_FOO;
    event->data[0] = byte;
    event->data[2] = 42;
    event->n = 1;
}

static void emit_bar(struct parser_event *event, uint8_t byte) {
    event->type = EVENT_BAR;
    event->data[0] = byte;
    event->n = 1;
}

static void emit_end(struct parser_event *event, uint8_t byte) {
    (void)byte;
    event->type = EVENT_END;
}

static const struct parser_state_transition start[] = {
    {.when = 'f', .dest = STATE_BODY, .act1 = emit_foo, .act2 = emit_end},
    {.when = 'F', .dest = STATE_BODY, .act1 = emit_foo, .act2 = emit_end},
};

static const struct parser_state_transition body[] = {
    {.when = '!', .dest = STATE_START, .act1 = emit_end},
    {.when = CLASS_HIGH | CLASS_OTHER, .dest = STATE_BODY, .act1 = emit_bar, .act2 = emit_foo},
    {.when = PARSER_ANY, .dest = STATE_BODY, .act1 = emit_bar, .act2 = emit_end},
};

static const struct parser_state_transition *states[] = {body, start};
static const size_t states_n[] = {ARRAY_LEN(body), ARRAY_LEN(start)};
static const struct parser_definition definition = {
    .states_count = ARRAY_LEN(states),
    .states = states,
    .states_n = states_n,
    .start_state = STATE_START,
};

static const unsigned classes[UINT8_MAX + 1] = {
    ['f'] = CLASS_OTHER, [0xfe] = CLASS_OTHER, [0xff] = CLASS_HIGH};

static void assert_byte_event(const struct parser_event *event, unsigned type, uint8_t byte) {
    ck_assert_ptr_nonnull(event);
    ck_assert_uint_eq(event->type, type);
    ck_assert_uint_eq(event->n, 1);
    ck_assert_uint_eq(event->data[0], byte);
}

/* NFR-003, NFR-013, NFR-017, FR-011 */
START_TEST(all_bytes_use_the_full_class_table) {
    struct parser parser;
    parser_init(&parser, parser_no_classes(), &definition);
    for (unsigned byte = 0; byte <= UINT8_MAX; byte++) {
        parser_reset(&parser);
        assert_byte_event(parser_feed(&parser, 'f'), EVENT_FOO, 'f');
        const struct parser_event *event = parser_feed(&parser, (uint8_t)byte);
        if (byte == '!') {
            ck_assert_uint_eq(event->type, EVENT_END);
            ck_assert_ptr_null(event->next);
        } else {
            assert_byte_event(event, EVENT_BAR, (uint8_t)byte);
            ck_assert_ptr_nonnull(event->next);
            ck_assert_uint_eq(event->next->type, EVENT_END);
        }
    }

    parser_init(&parser, classes, &definition);
    assert_byte_event(parser_feed(&parser, 'f'), EVENT_FOO, 'f');
    const struct parser_event *event = parser_feed(&parser, 0xff);
    assert_byte_event(event, EVENT_BAR, 0xff);
    assert_byte_event(event->next, EVENT_FOO, 0xff);
    ck_assert_ptr_null(event->next->next);
}
END_TEST

START_TEST(no_match_clears_the_previous_event_and_keeps_the_state) {
    struct parser parser;
    parser_init(&parser, classes, &definition);

    const struct parser_event *event = parser_feed(&parser, 'f');
    ck_assert_ptr_nonnull(event->next);
    parser_reset(&parser);
    event = parser_feed(&parser, 'x');
    ck_assert_uint_eq(event->type, PARSER_EVENT_NO_MATCH);
    ck_assert_uint_eq(event->n, 0);
    ck_assert_uint_eq(event->data[0], 0);
    ck_assert_uint_eq(event->data[1], 0);
    ck_assert_uint_eq(event->data[2], 0);
    ck_assert_ptr_null(event->next);

    event = parser_feed(&parser, 'F');
    assert_byte_event(event, EVENT_FOO, 'F');
    ck_assert_ptr_nonnull(event->next);
    ck_assert_uint_eq(event->next->type, EVENT_END);
    ck_assert_uint_eq(event->next->n, 0);
    ck_assert_ptr_null(event->next->next);
}
END_TEST

START_TEST(definition_rejects_invalid_states_actions_and_masks) {
    struct parser_state_transition transition = {.when = 'f', .dest = 0, .act1 = emit_foo};
    const struct parser_state_transition *test_states[] = {&transition};
    const size_t counts[] = {1};
    struct parser_definition invalid = {
        .states_count = ARRAY_LEN(test_states), .states = test_states, .states_n = counts};

    ck_assert(parser_definition_valid(&definition));
    ck_assert(parser_definition_valid(&invalid));
    ck_assert(!parser_definition_valid(NULL));

    invalid.states_count = 0;
    ck_assert(!parser_definition_valid(&invalid));
    invalid.states_count = ARRAY_LEN(test_states);

    invalid.start_state = invalid.states_count;
    ck_assert(!parser_definition_valid(&invalid));
    invalid.start_state = 0;

    invalid.states = NULL;
    ck_assert(!parser_definition_valid(&invalid));
    invalid.states = test_states;

    invalid.states_n = NULL;
    ck_assert(!parser_definition_valid(&invalid));
    invalid.states_n = counts;

    test_states[0] = NULL;
    ck_assert(!parser_definition_valid(&invalid));
    test_states[0] = &transition;

    transition.dest = invalid.states_count;
    ck_assert(!parser_definition_valid(&invalid));
    transition.dest = 0;

    transition.act1 = NULL;
    ck_assert(!parser_definition_valid(&invalid));
    transition.act1 = emit_foo;

    const int invalid_conditions[] = {-1, PARSER_ANY | 'f', CLASS_HIGH | 'f',
                                      CLASS_HIGH | PARSER_ANY};
    for (size_t i = 0; i < ARRAY_LEN(invalid_conditions); i++) {
        transition.when = invalid_conditions[i];
        ck_assert(!parser_definition_valid(&invalid));
    }
}
END_TEST

START_TEST(empty_state_returns_no_match) {
    const struct parser_state_transition *empty_states[] = {NULL};
    const size_t counts[] = {0};
    const struct parser_definition empty = {
        .states_count = ARRAY_LEN(empty_states), .states = empty_states, .states_n = counts};
    struct parser parser;

    ck_assert(parser_definition_valid(&empty));
    parser_init(&parser, parser_no_classes(), &empty);
    const struct parser_event *event = parser_feed(&parser, 0xff);
    ck_assert_uint_eq(event->type, PARSER_EVENT_NO_MATCH);
    ck_assert_uint_eq(event->n, 0);
    ck_assert_ptr_null(event->next);
}
END_TEST

struct expected_event {
    unsigned type;
    uint8_t n;
};

static const uint8_t sample[] = {'f', 0xfe, 0xff, 0, '!', 'x', 'F', '!'};

static void assert_sample_chunk(struct parser *parser, size_t offset, size_t length) {
    static const struct {
        struct expected_event first, second;
    } expected[] = {
        {{EVENT_FOO, 1}, {EVENT_END, 0}}, {{EVENT_BAR, 1}, {EVENT_FOO, 1}},
        {{EVENT_BAR, 1}, {EVENT_FOO, 1}}, {{EVENT_BAR, 1}, {EVENT_END, 0}},
        {{EVENT_END, 0}, {0, 0}},         {{PARSER_EVENT_NO_MATCH, 0}, {0, 0}},
        {{EVENT_FOO, 1}, {EVENT_END, 0}}, {{EVENT_END, 0}, {0, 0}},
    };

    for (size_t i = offset; i < offset + length; i++) {
        const struct parser_event *event = parser_feed(parser, sample[i]);
        ck_assert_uint_eq(event->type, expected[i].first.type);
        ck_assert_uint_eq(event->n, expected[i].first.n);
        ck_assert_uint_eq(event->data[0], event->n == 0 ? 0 : sample[i]);
        if (expected[i].second.type == 0) {
            ck_assert_ptr_null(event->next);
        } else {
            const struct parser_event *next = event->next;
            ck_assert_ptr_nonnull(next);
            ck_assert_uint_eq(next->type, expected[i].second.type);
            ck_assert_uint_eq(next->n, expected[i].second.n);
            ck_assert_uint_eq(next->data[0], next->n == 0 ? 0 : sample[i]);
            ck_assert_uint_eq(next->data[2], next->type == EVENT_FOO ? 42 : 0);
            ck_assert_ptr_null(next->next);
        }
    }
}

START_TEST(events_are_independent_of_chunk_boundaries) {
    struct parser parser;
    parser_init(&parser, classes, &definition);
    assert_sample_chunk(&parser, 0, sizeof sample);

    parser_reset(&parser);
    for (size_t i = 0; i < sizeof sample; i++) {
        assert_sample_chunk(&parser, i, 1);
    }

    for (uint32_t seed = 1; seed <= 100; seed++) {
        uint32_t random = seed;
        parser_reset(&parser);
        for (size_t offset = 0; offset < sizeof sample;) {
            random = random * UINT32_C(1664525) + UINT32_C(1013904223);
            size_t length = 1 + ((random >> 16) % (sizeof sample - offset));
            assert_sample_chunk(&parser, offset, length);
            offset += length;
        }
    }
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("parser");
    TCase *engine = tcase_create("engine");
    tcase_add_test(engine, all_bytes_use_the_full_class_table);
    tcase_add_test(engine, no_match_clears_the_previous_event_and_keeps_the_state);
    tcase_add_test(engine, definition_rejects_invalid_states_actions_and_masks);
    tcase_add_test(engine, empty_state_returns_no_match);
    tcase_add_test(engine, events_are_independent_of_chunk_boundaries);
    suite_add_tcase(suite, engine);
    return suite;
}
