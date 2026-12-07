/* Derived from
 * reference/course-material/parches/0008-stm.c-peque-o-motor-de-maquina-de-estados.patch by Juan F.
 * Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_CORE_STM_H
#define PROXYSOCKS5_CORE_STM_H

#include <stdbool.h>

struct selector_key;

struct state_definition {
    unsigned state;
    void (*on_arrival)(unsigned state, struct selector_key *key);
    void (*on_departure)(unsigned state, struct selector_key *key);
    unsigned (*on_read_ready)(struct selector_key *key);
    unsigned (*on_write_ready)(struct selector_key *key);
    unsigned (*on_block_ready)(struct selector_key *key);
    unsigned (*on_timeout)(struct selector_key *key);
};

struct state_machine {
    unsigned initial;
    unsigned error_state;
    unsigned states_count;
    const struct state_definition *states;
    const struct state_definition *current;
    bool closed;
    bool departing;
};

bool stm_init(struct state_machine *stm);
unsigned stm_state(const struct state_machine *stm);
unsigned stm_handler_read(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_write(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_block(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_timeout(struct state_machine *stm, struct selector_key *key);
void stm_handler_close(struct state_machine *stm, struct selector_key *key);

#endif
