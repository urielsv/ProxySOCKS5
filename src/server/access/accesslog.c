#include "accesslog.h"

#include "common/log.h"
#include "common/netutil.h"
#include "server/access/metrics.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ESCAPED_FIELD_MAX 255
#define TRUNCATION_MARK   ".."
#define DESTINATION_SIZE  (ESCAPED_FIELD_MAX + sizeof(":65535"))
#define TIMESTAMP_SIZE    sizeof("YYYY-MM-DDThh:mm:ssZ")

static void format_timestamp(time_t started, char out[TIMESTAMP_SIZE]) {
    struct tm utc;
    if (gmtime_r(&started, &utc) != NULL && utc.tm_year >= -1900 && utc.tm_year <= 8099) {
        int len =
            snprintf(out, TIMESTAMP_SIZE, "%04d-%02d-%02dT%02d:%02d:%02dZ", utc.tm_year + 1900,
                     utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
        if (len == (int)TIMESTAMP_SIZE - 1) {
            return;
        }
    }
    memcpy(out, "-", sizeof("-"));
}

static void escape_field(const uint8_t *bytes, size_t len, char out[ESCAPED_FIELD_MAX + 1]) {
    if (bytes == NULL || len == 0) {
        memcpy(out, "-", sizeof("-"));
        return;
    }

    static const char hex[] = "0123456789ABCDEF";
    size_t used = 0;
    /* Reserve room for the marker only if the complete field cannot fit. */
    size_t truncation_boundary = 0;
    for (size_t i = 0; i < len; i++) {
        const uint8_t byte = bytes[i];
        const size_t width = byte >= 0x21 && byte <= 0x7e ? 1 : 4;
        if (width > ESCAPED_FIELD_MAX - used) {
            memcpy(out + truncation_boundary, TRUNCATION_MARK, sizeof(TRUNCATION_MARK));
            return;
        }
        if (width == 1) {
            out[used++] = (char)byte;
        } else {
            out[used++] = '\\';
            out[used++] = 'x';
            out[used++] = hex[byte >> 4];
            out[used++] = hex[byte & 0x0f];
        }
        if (used <= ESCAPED_FIELD_MAX - (sizeof(TRUNCATION_MARK) - 1)) {
            truncation_boundary = used;
        }
    }
    out[used] = '\0';
}

static void format_address(const struct sockaddr *address, char *out, size_t cap) {
    int len = netutil_sockaddr_format(out, cap, address);
    if (len < 0 || (size_t)len >= cap) {
        memcpy(out, "-", sizeof("-"));
    }
}

static void format_destination(const struct access_dest *dest, char out[DESTINATION_SIZE]) {
    switch (dest->kind) {
    case ACCESS_DEST_IPV4: {
        struct sockaddr_in address = {
            .sin_family = AF_INET, .sin_port = htons(dest->port), .sin_addr = dest->addr.v4};
        format_address((const struct sockaddr *)&address, out, DESTINATION_SIZE);
        return;
    }
    case ACCESS_DEST_IPV6: {
        struct sockaddr_in6 address = {
            .sin6_family = AF_INET6, .sin6_port = htons(dest->port), .sin6_addr = dest->addr.v6};
        format_address((const struct sockaddr *)&address, out, DESTINATION_SIZE);
        return;
    }
    case ACCESS_DEST_DOMAIN:
        if (dest->addr.domain.name != NULL && dest->addr.domain.len != 0) {
            escape_field(dest->addr.domain.name, dest->addr.domain.len, out);
            size_t used = strlen(out);
            size_t available = DESTINATION_SIZE - used;
            int len = snprintf(out + used, available, ":%u", (unsigned)dest->port);
            if (len >= 0 && (size_t)len < available) {
                return;
            }
        }
        break;
    case ACCESS_DEST_NONE:
        break;
    }
    memcpy(out, "-", sizeof("-"));
}

static const char *format_outcome(const struct access_record *record, char reply[5]) {
    if (record->outcome == ACCESS_OUTCOME_AUTH_FAIL) {
        return "auth-fail";
    }
    if (record->outcome == ACCESS_OUTCOME_REPLY && record->reply <= 8) {
        memcpy(reply, "0x00", sizeof("0x00"));
        reply[3] = (char)('0' + record->reply);
        return reply;
    }
    return "-";
}

size_t accesslog_format(const struct access_record *r, char out[ACCESSLOG_LINE_MAX]) {
    char timestamp[TIMESTAMP_SIZE];
    char username[ESCAPED_FIELD_MAX + 1];
    char client[NETUTIL_ADDRSTRLEN];
    char requested[DESTINATION_SIZE];
    char connected[NETUTIL_ADDRSTRLEN];
    char reply[5];

    format_timestamp(r->started, timestamp);
    escape_field(r->username, r->username_len, username);
    format_address(r->client, client, sizeof(client));
    format_destination(&r->requested, requested);
    format_address(r->connected, connected, sizeof(connected));
    const char *outcome = format_outcome(r, reply);
    int len = snprintf(out, ACCESSLOG_LINE_MAX,
                       "%s %s %s %s %s %s %" PRIu64 " %" PRIu64 " %" PRIu64 ".%03" PRIu64 "\n",
                       timestamp, username, client, requested, connected, outcome, r->bytes_up,
                       r->bytes_down, r->duration_ms / 1000, r->duration_ms % 1000);
    if (len < 0 || len >= ACCESSLOG_LINE_MAX) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)len;
}

enum accesslog_state { ACCESSLOG_DETACHED, ACCESSLOG_ATTACHED, ACCESSLOG_FAILED };

struct accesslog_slot {
    uint16_t len;
    char line[ACCESSLOG_LINE_MAX];
};

struct accesslog {
    struct accesslog_slot *slots;
    size_t capacity;
    struct metrics *metrics;
    uint64_t next;
    uint64_t drain;
    char chunk[ACCESSLOG_CHUNK];
    size_t chunk_len;
    size_t chunk_off;
    enum accesslog_state state;
    fd_selector selector;
    int fd;
    int original_flags;
    bool flags_saved;
    bool registered;
    bool detaching;
    bool write_on;
};

static void fail_log(struct accesslog *log, const char *why);

static void want_write(struct accesslog *log) {
    if (log->state != ACCESSLOG_ATTACHED || log->write_on) {
        return;
    }
    if (selector_set_interest(log->selector, log->fd, OP_WRITE) != SELECTOR_SUCCESS) {
        fail_log(log, "could not subscribe to the access log");
        return;
    }
    log->write_on = true;
}

static void pause_write(struct accesslog *log) {
    if (!log->write_on) {
        return;
    }
    if (selector_set_interest(log->selector, log->fd, OP_NOOP) != SELECTOR_SUCCESS) {
        fail_log(log, "could not pause the access log");
        return;
    }
    log->write_on = false;
}

/* Stop calling back. Queries keep the records still held in the ring. */
static void fail_log(struct accesslog *log, const char *why) {
    if (log->state == ACCESSLOG_FAILED) {
        return;
    }
    log_emit(LOG_LEVEL_ERROR, "access log write failed: %s", why);
    log->state = ACCESSLOG_FAILED;
    log->drain = log->next;
    log->chunk_off = 0;
    log->chunk_len = 0;
    log->write_on = false;
    if (log->registered) {
        log->registered = false;
        (void)selector_unregister_fd(log->selector, log->fd);
    }
}

static void refill(struct accesslog *log) {
    log->chunk_off = 0;
    log->chunk_len = 0;
    while (log->drain < log->next) {
        const struct accesslog_slot *slot = &log->slots[log->drain % log->capacity];
        if (log->chunk_len + slot->len > ACCESSLOG_CHUNK) {
            break;
        }
        /* The chunk is a copy, so a later append may reuse this slot mid-write. */
        memcpy(log->chunk + log->chunk_len, slot->line, slot->len);
        log->chunk_len += slot->len;
        log->drain++;
    }
}

static void handle_write(struct selector_key *key) {
    struct accesslog *log = key->data;
    if (log->state != ACCESSLOG_ATTACHED) {
        return;
    }
    if (log->chunk_off == log->chunk_len) {
        refill(log);
    }
    if (log->chunk_off < log->chunk_len) {
        const ssize_t n =
            write(log->fd, log->chunk + log->chunk_off, log->chunk_len - log->chunk_off);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return;
            }
            fail_log(log, "write failed");
            return;
        }
        log->chunk_off += (size_t)n;
    }
    if (log->chunk_off == log->chunk_len && log->drain == log->next) {
        pause_write(log);
    }
}

static void handle_close(struct selector_key *key) {
    struct accesslog *log = key->data;
    log->registered = false;
    log->write_on = false;
    /* Unregister always runs this, including a detach that still owns the log. */
    if (log->state == ACCESSLOG_ATTACHED && !log->detaching) {
        log->state = ACCESSLOG_FAILED;
        log->drain = log->next;
        log->chunk_off = 0;
        log->chunk_len = 0;
    }
}

static const fd_handler accesslog_handler = {
    .handle_write = handle_write,
    .handle_close = handle_close,
};

struct accesslog *accesslog_new(size_t capacity, struct metrics *m) {
    if (capacity == 0) {
        return NULL;
    }
    struct accesslog *log = calloc(1, sizeof(*log));
    struct accesslog_slot *slots = calloc(capacity, sizeof(*slots));
    if (log == NULL || slots == NULL) {
        free(log);
        free(slots);
        return NULL;
    }
    log->slots = slots;
    log->capacity = capacity;
    log->metrics = m;
    log->state = ACCESSLOG_DETACHED;
    return log;
}

void accesslog_free(struct accesslog *log) {
    if (log == NULL) {
        return;
    }
    accesslog_detach(log);
    free(log->slots);
    free(log);
}

void accesslog_append(struct accesslog *log, const struct access_record *r) {
    if (log == NULL || r == NULL) {
        return;
    }
    char formatted[ACCESSLOG_LINE_MAX];
    const size_t len = accesslog_format(r, formatted);
    if (len == 0 || len > UINT16_MAX) {
        return;
    }
    if (log->state == ACCESSLOG_ATTACHED && log->next - log->drain == log->capacity) {
        log->drain++;
        if (log->metrics != NULL) {
            metrics_log_dropped(log->metrics);
        }
    }
    struct accesslog_slot *slot = &log->slots[log->next % log->capacity];
    memcpy(slot->line, formatted, len + 1);
    slot->len = (uint16_t)len;
    log->next++;
    if (log->state != ACCESSLOG_ATTACHED) {
        log->drain = log->next;
        return;
    }
    want_write(log);
}

int accesslog_attach(struct accesslog *log, fd_selector s, int fd) {
    if (log == NULL || s == NULL || fd < 0 || log->state != ACCESSLOG_DETACHED) {
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL);
    if (flags < 0) {
        log->state = ACCESSLOG_FAILED;
        return -1;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        log->state = ACCESSLOG_FAILED;
        return -1;
    }
    log->fd = fd;
    log->original_flags = flags;
    log->flags_saved = true;
    log->selector = s;
    const bool pending = log->drain < log->next || log->chunk_off < log->chunk_len;
    const fd_interest interest = pending ? OP_WRITE : OP_NOOP;
    if (selector_register(s, fd, &accesslog_handler, interest, log, NULL) != SELECTOR_SUCCESS) {
        (void)fcntl(fd, F_SETFL, flags);
        log->flags_saved = false;
        log->state = ACCESSLOG_FAILED;
        return -1;
    }
    log->registered = true;
    log->write_on = pending;
    log->state = ACCESSLOG_ATTACHED;
    return 0;
}

void accesslog_detach(struct accesslog *log) {
    if (log == NULL) {
        return;
    }
    if (log->flags_saved) {
        (void)fcntl(log->fd, F_SETFL, log->original_flags);
        log->flags_saved = false;
    }
    if (log->registered) {
        log->registered = false;
        log->write_on = false;
        log->detaching = true;
        (void)selector_unregister_fd(log->selector, log->fd);
        log->detaching = false;
    }
    log->chunk_off = 0;
    log->chunk_len = 0;
    log->drain = log->next;
    if (log->state != ACCESSLOG_FAILED) {
        log->state = ACCESSLOG_DETACHED;
    }
}

bool accesslog_pending(const struct accesslog *log) {
    return log != NULL && log->state == ACCESSLOG_ATTACHED &&
           (log->drain < log->next || log->chunk_off < log->chunk_len);
}

uint64_t accesslog_end(const struct accesslog *log) {
    return log == NULL ? 0 : log->next;
}

uint64_t accesslog_first(const struct accesslog *log, size_t n) {
    if (log == NULL) {
        return 0;
    }
    uint64_t held = log->next;
    if (held > log->capacity) {
        held = log->capacity;
    }
    if ((uint64_t)n < held) {
        held = (uint64_t)n;
    }
    return log->next - held;
}

bool accesslog_get(const struct accesslog *log, uint64_t seq, const char **line, size_t *len) {
    if (log == NULL || line == NULL || len == NULL || seq >= log->next ||
        log->next - seq > log->capacity) {
        return false;
    }
    const struct accesslog_slot *slot = &log->slots[seq % log->capacity];
    *line = slot->line;
    *len = slot->len;
    return true;
}
