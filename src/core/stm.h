/* Derived from
 * reference/course-material/parches/0008-stm.c-peque-o-motor-de-maquina-de-estados.patch by Juan F.
 * Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_CORE_STM_H
#define PROXYSOCKS5_CORE_STM_H

#include <stdbool.h>

/* Ownership: only on_arrival of a transition target may free the owner of the machine; event
 * handlers, the initial arrival and on_departure must not, because dispatch reads the machine
 * after them. A self-transition (a handler returning the current state) runs no hooks, so it does
 * not reset a deadline set by on_arrival. error_state's on_arrival must clear interest or end the
 * session, otherwise level-triggered poll keeps reporting the same event. */

struct selector_key; /* declaration only: no object in the header */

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
    unsigned states_count; /* a count: valid states are 0 .. states_count - 1 */
    const struct state_definition *states;
    const struct state_definition *current; /* NULL until the first event */
    bool closed;    /* set by stm_handler_close before it runs on_departure */
    bool departing; /* true while on_departure runs; events do nothing, close skips the hook */
};

bool stm_init(struct state_machine *stm);
unsigned stm_state(const struct state_machine *stm);
unsigned stm_handler_read(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_write(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_block(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_timeout(struct state_machine *stm, struct selector_key *key);
void stm_handler_close(struct state_machine *stm, struct selector_key *key);

#endif
