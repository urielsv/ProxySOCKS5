/* Derived from
 * reference/course-material/parches/0008-stm.c-peque-o-motor-de-maquina-de-estados.patch by Juan F.
 * Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "core/stm.h"

#include "common/log.h"
#include "core/selector.h"
#include "support/test_main.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct trace {
    unsigned values[8];
    size_t length;
};

static void record(struct selector_key *key, unsigned event) {
    struct trace *trace = key->data;
    ck_assert_uint_lt(trace->length, sizeof trace->values / sizeof trace->values[0]);
    trace->values[trace->length++] = event;
}

static void arrival(unsigned state, struct selector_key *key) {
    record(key, 10 + state);
}

static void departure(unsigned state, struct selector_key *key) {
    record(key, 20 + state);
}

static unsigned on_read(struct selector_key *key) {
    record(key, 30);
    return 1;
}

static unsigned on_timeout(struct selector_key *key) {
    record(key, 40);
    return 3;
}

static const struct state_definition states[] = {
    {.state = 0, .on_arrival = arrival, .on_departure = departure},
    {.state = 1, .on_arrival = arrival, .on_departure = departure, .on_timeout = on_timeout},
    {.state = 2, .on_arrival = arrival, .on_departure = departure, .on_read_ready = on_read},
};

/* NFR-006, NFR-008, NFR-017 */
START_TEST(initial_arrival_transition_timeout_and_close_follow_event_order) {
    struct trace trace = {0};
    struct selector_key key = {.data = &trace};
    struct state_machine stm = {
        .initial = 2, .error_state = 0, .states_count = 3, .states = states};

    ck_assert(stm_init(&stm));
    ck_assert_uint_eq(stm_state(&stm), 2);
    ck_assert_uint_eq(trace.length, 0);
    ck_assert_uint_eq(stm_handler_read(&stm, &key), 1);
    ck_assert_uint_eq(stm_handler_timeout(&stm, &key), 0);
    stm_handler_close(&stm, &key);
    stm_handler_close(&stm, &key);
    ck_assert_uint_eq(stm_handler_read(&stm, &key), 0);
    ck_assert_uint_eq(stm_handler_write(&stm, &key), 0);
    ck_assert_uint_eq(stm_handler_block(&stm, &key), 0);
    ck_assert_uint_eq(stm_handler_timeout(&stm, &key), 0);

    const unsigned expected[] = {12, 30, 22, 11, 40, 21, 10, 20};
    ck_assert_uint_eq(trace.length, sizeof expected / sizeof expected[0]);
    for (size_t i = 0; i < trace.length; i++) {
        ck_assert_uint_eq(trace.values[i], expected[i]);
    }
}
END_TEST

START_TEST(missing_handlers_enter_the_error_state_and_close_before_arrival_has_no_hook) {
    struct trace trace = {0};
    struct selector_key key = {.data = &trace};
    struct state_machine stm = {
        .initial = 2, .error_state = 0, .states_count = 3, .states = states};

    ck_assert(stm_init(&stm));
    stm_handler_close(&stm, &key);
    ck_assert_uint_eq(stm_handler_write(&stm, &key), 2);
    ck_assert_uint_eq(trace.length, 0);

    ck_assert(stm_init(&stm));
    ck_assert_uint_eq(stm_handler_block(&stm, &key), 0);
    ck_assert_uint_eq(trace.length, 3);
    ck_assert_uint_eq(trace.values[0], 12);
    ck_assert_uint_eq(trace.values[1], 22);
    ck_assert_uint_eq(trace.values[2], 10);
}
END_TEST

/* NFR-006, criterion 47: both error paths log a line naming the state and the event. */
START_TEST(error_transitions_log_the_state_and_event) {
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    const enum log_level saved_level = log_get_level();
    log_init("stm_test", fds[1]);

    struct trace trace = {0};
    struct selector_key key = {.data = &trace};
    struct state_machine stm = {
        .initial = 1, .error_state = 0, .states_count = 3, .states = states};
    ck_assert(stm_init(&stm));
    ck_assert_uint_eq(stm_handler_timeout(&stm, &key), 0);
    ck_assert_uint_eq(stm_handler_block(&stm, &key), 0);

    log_init("socks5", STDERR_FILENO);
    log_set_level(saved_level);
    ck_assert_int_eq(close(fds[1]), 0);
    char output[2 * LOG_LINE_MAX + 1];
    size_t used = 0;
    ssize_t count;
    while ((count = read(fds[0], output + used, sizeof output - 1 - used)) > 0) {
        used += (size_t)count;
    }
    ck_assert_int_eq(count, 0);
    ck_assert_int_eq(close(fds[0]), 0);
    output[used] = '\0';
    ck_assert_ptr_nonnull(
        strstr(output, "stm_test error: state 1 returned invalid state 3 on timeout\n"));
    ck_assert_ptr_nonnull(strstr(output, "stm_test error: state 0 has no block handler\n"));
}
END_TEST

static unsigned stay(struct selector_key *key) {
    record(key, 50);
    return 0;
}

/* NFR-017, criterion 46: returning the current state is not a transition. */
START_TEST(returning_the_current_state_runs_no_hooks) {
    const struct state_definition definitions[] = {
        {.state = 0, .on_arrival = arrival, .on_departure = departure, .on_write_ready = stay},
    };
    struct trace trace = {0};
    struct selector_key key = {.data = &trace};
    struct state_machine stm = {.states_count = 1, .states = definitions};

    ck_assert(stm_init(&stm));
    ck_assert_uint_eq(stm_handler_write(&stm, &key), 0);
    ck_assert_uint_eq(stm_handler_write(&stm, &key), 0);

    const unsigned expected[] = {10, 50, 50};
    ck_assert_uint_eq(trace.length, sizeof expected / sizeof expected[0]);
    for (size_t i = 0; i < trace.length; i++) {
        ck_assert_uint_eq(trace.values[i], expected[i]);
    }
}
END_TEST

START_TEST(invalid_state_definitions_are_rejected) {
    const struct state_definition unordered[] = {{.state = 0}, {.state = 2}};
    struct state_machine stm = {
        .initial = 0, .error_state = 0, .states_count = 0, .states = states};
    ck_assert(!stm_init(&stm));
    stm.states_count = 3;
    stm.initial = 3;
    ck_assert(!stm_init(&stm));
    stm.initial = 2;
    stm.error_state = 3;
    ck_assert(!stm_init(&stm));
    stm.error_state = 0;
    stm.initial = 0;
    stm.states_count = 2;
    stm.states = unordered;
    ck_assert(!stm_init(&stm));
}
END_TEST

struct close_on_departure {
    struct state_machine *machine;
    unsigned calls;
};

static void close_during_departure(unsigned state, struct selector_key *key) {
    struct close_on_departure *context = key->data;
    ck_assert_uint_eq(state, 0);
    context->calls++;
    stm_handler_close(context->machine, key);
}

static unsigned next_state(struct selector_key *key) {
    (void)key;
    return 1;
}

/* NFR-017 */
START_TEST(closing_during_departure_does_not_repeat_the_hook) {
    const struct state_definition definitions[] = {
        {.state = 0, .on_departure = close_during_departure, .on_read_ready = next_state},
        {.state = 1},
    };
    struct state_machine machine = {.states_count = 2, .states = definitions};
    struct close_on_departure context = {.machine = &machine};
    struct selector_key key = {.data = &context};

    ck_assert(stm_init(&machine));
    ck_assert_uint_eq(stm_handler_read(&machine, &key), 0);
    stm_handler_close(&machine, &key);
    ck_assert_uint_eq(context.calls, 1);
}
END_TEST

static void dispose_on_arrival(unsigned state, struct selector_key *key) {
    struct state_machine *machine = key->data;
    ck_assert_uint_eq(state, 1);
    stm_handler_close(machine, key);
    free(machine);
    key->data = NULL;
}

/* NFR-017: DONE may release the session that owns its state machine. */
START_TEST(terminal_arrival_can_dispose_the_owner) {
    const struct state_definition definitions[] = {
        {.state = 0, .on_read_ready = next_state},
        {.state = 1, .on_arrival = dispose_on_arrival},
    };
    struct state_machine *machine = malloc(sizeof *machine);
    ck_assert_ptr_nonnull(machine);
    *machine = (struct state_machine){.states_count = 2, .states = definitions};
    struct selector_key key = {.data = machine};

    ck_assert(stm_init(machine));
    ck_assert_uint_eq(stm_handler_read(machine, &key), 1);
    ck_assert_ptr_null(key.data);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("stm");
    TCase *tc = tcase_create("transitions");
    tcase_add_test(tc, initial_arrival_transition_timeout_and_close_follow_event_order);
    tcase_add_test(tc, missing_handlers_enter_the_error_state_and_close_before_arrival_has_no_hook);
    tcase_add_test(tc, error_transitions_log_the_state_and_event);
    tcase_add_test(tc, returning_the_current_state_runs_no_hooks);
    tcase_add_test(tc, invalid_state_definitions_are_rejected);
    tcase_add_test(tc, closing_during_departure_does_not_repeat_the_hook);
    tcase_add_test(tc, terminal_arrival_can_dispose_the_owner);
    suite_add_tcase(suite, tc);
    return suite;
}
