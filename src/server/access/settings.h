#ifndef PROXYSOCKS5_ACCESS_SETTINGS_H
#define PROXYSOCKS5_ACCESS_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum setting_id {
    SETTING_NO_AUTH,
    SETTING_ALLOW_LOOPBACK,
    SETTING_MAX_CLIENTS,
    SETTING_IO_BUFFER_SIZE,
    SETTING_HANDSHAKE_TIMEOUT,
    SETTING_RESOLVE_TIMEOUT,
    SETTING_CONNECT_TIMEOUT,
    SETTING_IDLE_TIMEOUT,
    SETTING_MGMT_IDLE_TIMEOUT,
    SETTING_LOG_LEVEL,
    SETTING_KEEP_SESSIONS_ON_DELETE,
    SETTING_DISSECTORS,
    SETTING_COUNT,
};

enum settings_result { SETTINGS_OK, SETTINGS_UNKNOWN, SETTINGS_INVALID };

#define SETTINGS_VALUE_MAX 16

struct settings;

struct settings *settings_new(void);
void settings_free(struct settings *s);

bool settings_lookup(const char *name, size_t len, enum setting_id *out);
const char *settings_name(enum setting_id id);
enum settings_result settings_set(struct settings *s, enum setting_id id, const char *value,
                                  size_t len);
size_t settings_render(const struct settings *s, enum setting_id id, char out[SETTINGS_VALUE_MAX]);

bool settings_bool(const struct settings *s, enum setting_id id);
uint32_t settings_uint(const struct settings *s, enum setting_id id);

void settings_set_socks_nonloopback(struct settings *s, bool nonloopback);

#endif
