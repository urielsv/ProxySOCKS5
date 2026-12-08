/* Derived from
 * reference/course-material/parches/0005-parser.c-peque-o-motor-para-parsers-lexers.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_COMMON_PARSER_H
#define PROXYSOCKS5_COMMON_PARSER_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PARSER_ANY = 1 << 8 };
#define PARSER_EVENT_NO_MATCH UINT_MAX

struct parser_event {
    unsigned type;
    uint8_t data[3];
    uint8_t n;
    struct parser_event *next;
};

struct parser_state_transition {
    /* A literal byte, PARSER_ANY, or a mask of bits above PARSER_ANY. */
    int when;
    unsigned dest;
    void (*act1)(struct parser_event *ret, uint8_t c);
    void (*act2)(struct parser_event *ret, uint8_t c);
};

struct parser_definition {
    unsigned states_count;
    const struct parser_state_transition **states;
    const size_t *states_n;
    unsigned start_state;
};

struct parser {
    const unsigned *classes;
    const struct parser_definition *def;
    unsigned state;
    struct parser_event e1, e2;
};

bool parser_definition_valid(const struct parser_definition *def);

/* The definition and the 256-entry class table must outlive the parser. */
void parser_init(struct parser *p, const unsigned *classes, const struct parser_definition *def);
void parser_reset(struct parser *p);

/* First matching transition wins. The returned events are reused on the next feed. */
const struct parser_event *parser_feed(struct parser *p, uint8_t c);
const unsigned *parser_no_classes(void);

#endif
