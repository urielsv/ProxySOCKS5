#ifndef PROXYSOCKS5_SOCKS5_CONNECTOR_H
#define PROXYSOCKS5_SOCKS5_CONNECTOR_H

#include "core/selector.h"
#include "dest.h"
#include <netdb.h>

struct connector_tally {
    unsigned attempts; /* connect() calls, excluding confirmed self-connections */
    unsigned denied;   /* candidates excluded by policy, including self-connections */
    unsigned invalid;  /* unspecified candidates */
    bool any_refused;
    int last_error; /* errno of the last failed attempt; ETIMEDOUT for our deadline */
};

enum socks5_reply connector_reply_from_errno(int err);
enum socks5_reply connector_failure_reply(const struct connector_tally *t);

struct settings;
struct metrics;

struct connector_env {
    fd_selector selector;
    const fd_handler *handler; /* Owns close and metrics_fd_closed after registration. */
    void *data;                /* the session */
    const struct dest_listeners *listeners;
    const struct settings *settings;
    struct metrics *metrics;
    int (*connect_socket)(int, const struct sockaddr *, socklen_t); /* NULL uses connect */
};

enum connector_status { CONNECTOR_PENDING, CONNECTOR_CONNECTED, CONNECTOR_FAILED };

struct connector {
    struct connector_env env;
    struct addrinfo *list; /* owned; NULL for a single address */
    const struct addrinfo *next;
    struct sockaddr_storage single;
    socklen_t single_len;
    bool single_pending;
    int fd; /* attempt socket, -1 when none */
    bool registered;
    bool attempt_started;
    bool retry_connect;
    int64_t deadline_ms;
    enum connector_status status;
    struct sockaddr_storage peer;
    socklen_t peer_len; /* address of the current or connected attempt */
    struct connector_tally tally;
};

void connector_init_address(struct connector *c, const struct connector_env *env,
                            const struct sockaddr *a, socklen_t len);
void connector_init_list(struct connector *c, const struct connector_env *env,
                         struct addrinfo *list); /* takes ownership */
enum connector_status
connector_start(struct connector *c); /* tries candidates until one is pending or connected */
enum connector_status connector_on_writable(struct connector *c); /* reads SO_ERROR */
enum connector_status connector_on_timeout(struct connector *c);
int connector_registered_fd(const struct connector *c);
enum socks5_reply connector_attempt_reply(const struct connector *c);
const struct sockaddr *connector_peer(const struct connector *c);
int connector_take_fd(struct connector *c); /* after CONNECTED; the fd stays registered */
/* The caller keeps the session alive across synchronous close callbacks. */
void connector_release(struct connector *c); /* idempotent: drops the attempt, frees the list */

#endif
