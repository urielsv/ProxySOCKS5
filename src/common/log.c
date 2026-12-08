#include "common/log.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct {
    char program[33];
    int fd;
    enum log_level level;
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

void log_emit(enum log_level level, const char *fmt, ...) {
    if (!log_enabled(level)) {
        return;
    }
    const int saved_errno = errno;
    char line[LOG_LINE_MAX + 1];
    va_list args;
    va_start(args, fmt);
    const size_t length = format_line(line, level, fmt, args);
    va_end(args);
    if (length != 0) {
        write_direct(line, length);
    }
    errno = saved_errno;
}
