/* Derived from
 * reference/course-material/parches/0005-parser.c-peque-o-motor-para-parsers-lexers.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "common/parser.h"

#include <assert.h>

static const unsigned no_classes[UINT8_MAX + 1] = {0};

bool parser_definition_valid(const struct parser_definition *def) {
    if (def == NULL || def->start_state >= def->states_count || def->states == NULL ||
        def->states_n == NULL) {
        return false;
    }

    const unsigned reserved_bits = PARSER_ANY | UINT8_MAX;
    for (unsigned state = 0; state < def->states_count; state++) {
        const struct parser_state_transition *transitions = def->states[state];
        const size_t count = def->states_n[state];
        if (transitions == NULL && count != 0) {
            return false;
        }
        for (size_t i = 0; i < count; i++) {
            const struct parser_state_transition *transition = &transitions[i];
            const int when = transition->when;
            if (transition->dest >= def->states_count || transition->act1 == NULL || when < 0 ||
                (when > PARSER_ANY && ((unsigned)when & reserved_bits) != 0)) {
                return false;
            }
        }
    }
    return true;
}

void parser_init(struct parser *p, const unsigned *classes, const struct parser_definition *def) {
    assert(parser_definition_valid(def));
    *p = (struct parser){.classes = classes, .def = def, .state = def->start_state};
}

void parser_reset(struct parser *p) {
    p->state = p->def->start_state;
}

static bool transition_matches(int when, uint8_t byte, unsigned classes) {
    if (when < PARSER_ANY) {
        return when == byte;
    }
    return when == PARSER_ANY || ((unsigned)when & classes) != 0;
}

const struct parser_event *parser_feed(struct parser *p, uint8_t c) {
    p->e1 = (struct parser_event){0};
    p->e2 = (struct parser_event){0};

    const struct parser_state_transition *transitions = p->def->states[p->state];
    const size_t count = p->def->states_n[p->state];
    const unsigned classes = p->classes[c];

    for (size_t i = 0; i < count; i++) {
        const struct parser_state_transition *transition = &transitions[i];
        if (transition_matches(transition->when, c, classes)) {
            transition->act1(&p->e1, c);
            if (transition->act2 != NULL) {
                transition->act2(&p->e2, c);
                p->e1.next = &p->e2;
            }
            p->state = transition->dest;
            return &p->e1;
        }
    }

    p->e1.type = PARSER_EVENT_NO_MATCH;
    return &p->e1;
}

const unsigned *parser_no_classes(void) {
    return no_classes;
}
