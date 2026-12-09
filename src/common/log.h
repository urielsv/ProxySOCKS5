#ifndef PROXYSOCKS5_COMMON_LOG_H
#define PROXYSOCKS5_COMMON_LOG_H

#include <stdbool.h>

enum log_level { LOG_LEVEL_ERROR, LOG_LEVEL_WARN, LOG_LEVEL_INFO, LOG_LEVEL_DEBUG };

enum log_drain_status { LOG_DRAIN_EMPTY, LOG_DRAIN_MORE, LOG_DRAIN_ERROR };

enum log_detach_mode { LOG_DETACH_FLUSH, LOG_DETACH_DISCARD };

#define LOG_LINE_MAX  512
#define LOG_RING_SIZE 16384

#if defined(__GNUC__)
#define LOG_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define LOG_PRINTF(f, a)
#endif

/* Sanitises and keeps at most 32 bytes of program; resets the level to info. */
void log_init(const char *program, int fd);
void log_set_level(enum log_level level);
enum log_level log_get_level(void);
bool log_enabled(enum log_level level);
bool log_level_parse(const char *s, enum log_level *out);
const char *log_level_name(enum log_level level);
void log_emit(enum log_level level, const char *fmt, ...) LOG_PRINTF(2, 3);
/* For warnings the specification requires at every configured log level. */
void log_emit_required_warning(const char *fmt, ...) LOG_PRINTF(1, 2);

/* The attached descriptor must already be non-blocking. */
void log_attach(void (*notify)(void *ctx), void *ctx);
/* FLUSH writes the whole ring and the drop report; the descriptor should be blocking by then. */
void log_detach(enum log_detach_mode mode);
bool log_pending(void);
enum log_drain_status log_drain(void);
int log_descriptor(void);
void *log_attachment(void (*notify)(void *ctx));

#endif
