/* Derived from
 * reference/course-material/parches/0008-stm.c-peque-o-motor-de-maquina-de-estados.patch by Juan F.
 * Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "core/stm.h"

#include "common/log.h"

#include <stddef.h>

enum event_kind { EVENT_READ, EVENT_WRITE, EVENT_BLOCK, EVENT_TIMEOUT };

static const char *const event_names[] = {"read", "write", "block", "timeout"};

bool stm_init(struct state_machine *stm) {
    if (stm == NULL || stm->states == NULL || stm->initial >= stm->states_count ||
        stm->error_state >= stm->states_count) {
        return false;
    }
    for (unsigned i = 0; i < stm->states_count; i++) {
        if (stm->states[i].state != i) {
            return false;
        }
    }
    stm->current = NULL;
    stm->closed = false;
    stm->departing = false;
    return true;
}

unsigned stm_state(const struct state_machine *stm) {
    return stm->current == NULL ? stm->initial : stm->current->state;
}

static void arrive(struct state_machine *stm, unsigned state, struct selector_key *key) {
    stm->current = &stm->states[state];
    if (stm->current->on_arrival != NULL) {
        stm->current->on_arrival(state, key);
    }
}

static unsigned dispatch(struct state_machine *stm, struct selector_key *key,
                         enum event_kind event) {
    if (!stm->closed && stm->current == NULL) {
        arrive(stm, stm->initial, key);
    }
    if (stm->closed || stm->departing) {
        return stm_state(stm);
    }

    const struct state_definition *old = stm->current;
    unsigned (*handler)(struct selector_key *) = NULL;
    switch (event) {
    case EVENT_READ:
        handler = old->on_read_ready;
        break;
    case EVENT_WRITE:
        handler = old->on_write_ready;
        break;
    case EVENT_BLOCK:
        handler = old->on_block_ready;
        break;
    case EVENT_TIMEOUT:
        handler = old->on_timeout;
        break;
    }

    unsigned next = stm->error_state;
    if (handler == NULL) {
        log_emit(LOG_LEVEL_ERROR, "state %u has no %s handler", old->state, event_names[event]);
    } else {
        next = handler(key);
        if (next >= stm->states_count) {
            log_emit(LOG_LEVEL_ERROR, "state %u returned invalid state %u on %s", old->state, next,
                     event_names[event]);
            next = stm->error_state;
        }
    }
    if (!stm->closed && next != old->state) {
        if (old->on_departure != NULL) {
            stm->departing = true;
            old->on_departure(old->state, key);
            stm->departing = false;
        }
        if (!stm->closed) {
            /* A terminal arrival can release the session that owns the STM. */
            arrive(stm, next, key);
            return next;
        }
    }
    return stm_state(stm);
}

unsigned stm_handler_read(struct state_machine *stm, struct selector_key *key) {
    return dispatch(stm, key, EVENT_READ);
}

unsigned stm_handler_write(struct state_machine *stm, struct selector_key *key) {
    return dispatch(stm, key, EVENT_WRITE);
}

unsigned stm_handler_block(struct state_machine *stm, struct selector_key *key) {
    return dispatch(stm, key, EVENT_BLOCK);
}

unsigned stm_handler_timeout(struct state_machine *stm, struct selector_key *key) {
    return dispatch(stm, key, EVENT_TIMEOUT);
}

void stm_handler_close(struct state_machine *stm, struct selector_key *key) {
    if (stm->closed) {
        return;
    }
    stm->closed = true;
    if (!stm->departing && stm->current != NULL && stm->current->on_departure != NULL) {
        stm->current->on_departure(stm->current->state, key);
    }
}
