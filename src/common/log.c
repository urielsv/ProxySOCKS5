#include "common/log.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct {
    char program[33];
    int fd;
    enum log_level level;
    char ring[LOG_RING_SIZE];
    size_t tail, used, dropped;
    bool attached, failed;
    void (*notify)(void *);
    void *notify_context;
} logger = {.program = "socks5", .fd = STDERR_FILENO, .level = LOG_LEVEL_INFO};

static const char *const levels[] = {"error", "warn", "info", "debug"};

void log_init(const char *program, int fd) {
    const size_t length = strnlen(program, sizeof logger.program - 1);
    memcpy(logger.program, program, length);
    for (size_t i = 0; i < length; i++) {
        const unsigned char c = (unsigned char)logger.program[i];
        if (c < 0x20 || c == 0x7f) {
            logger.program[i] = '?';
        }
    }
    logger.program[length] = '\0';
    logger.fd = fd;
    logger.level = LOG_LEVEL_INFO;
}

void log_set_level(enum log_level level) {
    logger.level = level;
}

enum log_level log_get_level(void) {
    return logger.level;
}

bool log_enabled(enum log_level level) {
    return (unsigned)level <= LOG_LEVEL_DEBUG && level <= logger.level;
}

bool log_level_parse(const char *s, enum log_level *out) {
    for (unsigned i = 0; i <= LOG_LEVEL_DEBUG; i++) {
        if (strcmp(s, levels[i]) == 0) {
            *out = (enum log_level)i;
            return true;
        }
    }
    return false;
}

const char *log_level_name(enum log_level level) {
    return (unsigned)level <= LOG_LEVEL_DEBUG ? levels[level] : "unknown";
}

static size_t format_line(char line[LOG_LINE_MAX + 1], enum log_level level, const char *fmt,
                          va_list args) {
    struct timespec now;
    struct tm utc;
    char date[20];
    if (clock_gettime(CLOCK_REALTIME, &now) < 0 || gmtime_r(&now.tv_sec, &utc) == NULL ||
        strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &utc) != sizeof date - 1) {
        return 0;
    }
    int header = snprintf(line, LOG_LINE_MAX + 1, "%s.%03ldZ %s %s: ", date, now.tv_nsec / 1000000,
                          logger.program, log_level_name(level));
    if (header < 0 || header >= LOG_LINE_MAX - 4) {
        return 0;
    }
    const size_t room = LOG_LINE_MAX - (size_t)header;
    /* The variadic entry points initialize args before passing it here. */
    // NOLINTNEXTLINE(clang-analyzer-valist.Uninitialized)
    int length = vsnprintf(line + header, room, fmt, args);
    if (length < 0) {
        return 0;
    }

    const bool truncated = (size_t)length >= room;
    const size_t body = truncated ? room - 4 : (size_t)length;
    for (size_t i = 0; i < body; i++) {
        const unsigned char c = (unsigned char)line[header + i];
        if (c < 0x20 || c == 0x7f) {
            line[header + i] = '?';
        }
    }
    const char *suffix = truncated ? "...\n" : "\n";
    const size_t suffix_length = truncated ? 4 : 1;
    memcpy(line + header + body, suffix, suffix_length);
    return (size_t)header + body + suffix_length;
}

static void write_direct(const char *line, size_t length) {
    ssize_t result;
    do {
        result = write(logger.fd, line, length);
    } while (result < 0 && errno == EINTR);
}

static void append_line(const char *line, size_t length) {
    const size_t head = (logger.tail + logger.used) % sizeof logger.ring;
    const size_t contiguous = sizeof logger.ring - head;
    const size_t first = length < contiguous ? length : contiguous;
    memcpy(logger.ring + head, line, first);
    memcpy(logger.ring, line + first, length - first);
    logger.used += length;
}

static size_t format_drop_notice(char *line, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const size_t length = format_line(line, LOG_LEVEL_WARN, fmt, args);
    va_end(args);
    return length;
}

static void count_drop(void) {
    if (logger.dropped != SIZE_MAX) {
        logger.dropped++;
    }
}

static void enqueue_line(const char *line, size_t length) {
    const size_t available = sizeof logger.ring - logger.used;
    if (length > available) {
        count_drop();
        return;
    }
    const bool was_empty = logger.used == 0;
    if (logger.dropped != 0) {
        char notice[LOG_LINE_MAX + 1];
        const size_t notice_len =
            format_drop_notice(notice, "%zu log lines dropped", logger.dropped);
        /* The line goes in only with its drop report, so no gap passes unreported. */
        if (notice_len > available - length) {
            count_drop();
            return;
        }
        if (notice_len != 0) {
            append_line(notice, notice_len);
            logger.dropped = 0;
        }
    }
    append_line(line, length);
    if (was_empty && logger.notify != NULL) {
        logger.notify(logger.notify_context);
    }
}

static void emit_line(enum log_level level, const char *fmt, va_list args) {
    const int saved_errno = errno;
    char line[LOG_LINE_MAX + 1];
    const size_t length = format_line(line, level, fmt, args);
    if (length != 0) {
        if (logger.attached) {
            enqueue_line(line, length);
        } else {
            write_direct(line, length);
        }
    }
    errno = saved_errno;
}

void log_emit(enum log_level level, const char *fmt, ...) {
    if (!log_enabled(level)) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    emit_line(level, fmt, args);
    va_end(args);
}

void log_emit_required_warning(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    emit_line(LOG_LEVEL_WARN, fmt, args);
    va_end(args);
}

void log_attach(void (*notify)(void *), void *ctx) {
    logger.attached = true;
    logger.failed = false;
    logger.tail = logger.used = logger.dropped = 0;
    logger.notify = notify;
    logger.notify_context = ctx;
}

int log_descriptor(void) {
    return logger.fd;
}

void *log_attachment(void (*notify)(void *)) {
    return logger.attached && logger.notify == notify ? logger.notify_context : NULL;
}

bool log_pending(void) {
    return logger.used != 0;
}

enum log_drain_status log_drain(void) {
    if (!log_pending()) {
        return LOG_DRAIN_EMPTY;
    }
    if (logger.failed) {
        return LOG_DRAIN_ERROR;
    }
    size_t count = sizeof logger.ring - logger.tail;
    if (count > logger.used) {
        count = logger.used;
    }
    if (count > PIPE_BUF) {
        count = PIPE_BUF;
    }

    const ssize_t written = write(logger.fd, logger.ring + logger.tail, count);
    if (written > 0) {
        logger.tail = (logger.tail + (size_t)written) % sizeof logger.ring;
        logger.used -= (size_t)written;
        return log_pending() ? LOG_DRAIN_MORE : LOG_DRAIN_EMPTY;
    }
    if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return LOG_DRAIN_MORE;
    }
    logger.failed = true;
    return LOG_DRAIN_ERROR;
}

static bool flush_ring(void) {
    while (log_pending()) {
        size_t count = sizeof logger.ring - logger.tail;
        if (count > logger.used) {
            count = logger.used;
        }
        const ssize_t written = write(logger.fd, logger.ring + logger.tail, count);
        if (written > 0) {
            logger.tail = (logger.tail + (size_t)written) % sizeof logger.ring;
            logger.used -= (size_t)written;
        } else if (written == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

void log_detach(enum log_detach_mode mode) {
    if (mode == LOG_DETACH_FLUSH && logger.attached && !logger.failed && flush_ring() &&
        logger.dropped != 0) {
        char notice[LOG_LINE_MAX + 1];
        const size_t length = format_drop_notice(notice, "%zu log lines dropped", logger.dropped);
        if (length != 0) {
            write_direct(notice, length);
        }
    }
    logger.attached = false;
    logger.failed = false;
    logger.tail = logger.used = logger.dropped = 0;
    logger.notify = NULL;
    logger.notify_context = NULL;
}
