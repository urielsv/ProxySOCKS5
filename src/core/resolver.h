/* Derived from
 * reference/course-material/parches/0007-selector.c-un-muliplexor-de-entrada-salida.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_CORE_RESOLVER_H
#define PROXYSOCKS5_CORE_RESOLVER_H

#include "core/selector.h"

#include <netdb.h>
#include <stdint.h>

struct resolver;

typedef int (*resolver_lookup_fn)(const char *host, const char *port, const struct addrinfo *hints,
                                  struct addrinfo **res);

struct resolver_config {
    unsigned workers;
    unsigned queue_capacity;
    resolver_lookup_fn lookup;
};

/* A zeroed id is never valid: resolver_cancel and resolver_take on it return RESOLVER_STALE. */
typedef struct {
    uint32_t slot;
    uint32_t gen;
} resolver_job_id;

enum resolver_status {
    RESOLVER_OK,
    RESOLVER_FULL,
    RESOLVER_IARGS,
    RESOLVER_STALE,
    RESOLVER_ENOMEM,
    RESOLVER_ETHREAD
};

struct resolver_result {
    int gai_error;
    int sys_errno;
    struct addrinfo *addrs;
    uint32_t latency_ms;
};

/* Every function here runs on the selector thread only; drain and deferred-destroy state is
 * unlocked. Destroy the resolver before its selector. */
struct resolver *resolver_new(fd_selector s, const struct resolver_config *cfg);
/* Inside handle_block the destroy is deferred until the drain unwinds, so that callback must not
 * destroy the selector. */
void resolver_destroy(struct resolver *r);
enum resolver_status resolver_submit(struct resolver *r, const char *host, uint16_t port,
                                     selector_id owner, resolver_job_id *out);
/* Take the result during the owner's block callback. The caller owns addrs afterwards. */
enum resolver_status resolver_take(struct resolver *r, resolver_job_id id,
                                   struct resolver_result *out);
enum resolver_status resolver_cancel(struct resolver *r, resolver_job_id id);

#endif
