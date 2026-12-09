#include "settings.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/cli.h"
#include "common/log.h"

enum setting_type { TYPE_BOOL, TYPE_UINT, TYPE_LOG_LEVEL };

struct setting_definition {
    const char *name;
    enum setting_type type;
    uint32_t initial;
    uint32_t min, max;
};

static const struct setting_definition definitions[SETTING_COUNT] = {
    [SETTING_NO_AUTH] = {"no-auth", TYPE_BOOL, false, 0, 0},
    [SETTING_ALLOW_LOOPBACK] = {"allow-loopback", TYPE_BOOL, false, 0, 0},
    [SETTING_MAX_CLIENTS] = {"max-clients", TYPE_UINT, 1000, 1, 65535},
    [SETTING_IO_BUFFER_SIZE] = {"io-buffer-size", TYPE_UINT, 4096, 512, 65536},
    [SETTING_HANDSHAKE_TIMEOUT] = {"handshake-timeout", TYPE_UINT, 10, 1, 600},
    [SETTING_RESOLVE_TIMEOUT] = {"resolve-timeout", TYPE_UINT, 5, 1, 60},
    [SETTING_CONNECT_TIMEOUT] = {"connect-timeout", TYPE_UINT, 5, 1, 60},
    [SETTING_IDLE_TIMEOUT] = {"idle-timeout", TYPE_UINT, 300, 1, 86400},
    [SETTING_MGMT_IDLE_TIMEOUT] = {"mgmt-idle-timeout", TYPE_UINT, 300, 10, 86400},
    [SETTING_LOG_LEVEL] = {"log-level", TYPE_LOG_LEVEL, LOG_LEVEL_INFO, 0, 0},
    [SETTING_KEEP_SESSIONS_ON_DELETE] = {"keep-sessions-on-delete", TYPE_BOOL, false, 0, 0},
    [SETTING_DISSECTORS] = {"dissectors", TYPE_BOOL, true, 0, 0},
};

struct settings {
    uint32_t value[SETTING_COUNT];
    bool socks_nonloopback;
};

struct settings *settings_new(void) {
    struct settings *s = malloc(sizeof(*s));
    if (s != NULL) {
        for (size_t i = 0; i < SETTING_COUNT; i++) {
            s->value[i] = definitions[i].initial;
        }
        s->socks_nonloopback = false;
    }
    return s;
}

void settings_free(struct settings *s) {
    free(s);
}

static bool name_matches(const char *name, size_t len, const char *canonical) {
    if (len != strlen(canonical)) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char byte = (unsigned char)name[i];
        if (byte >= 'A' && byte <= 'Z') {
            byte += 'a' - 'A';
        }
        if (byte != (unsigned char)canonical[i]) {
            return false;
        }
    }
    return true;
}

bool settings_lookup(const char *name, size_t len, enum setting_id *out) {
    for (size_t i = 0; i < SETTING_COUNT; i++) {
        if (name_matches(name, len, definitions[i].name)) {
            *out = (enum setting_id)i;
            return true;
        }
    }
    return false;
}

const char *settings_name(enum setting_id id) {
    return (unsigned)id < SETTING_COUNT ? definitions[id].name : NULL;
}

static bool parse_value(const struct setting_definition *def, const char *value, size_t len,
                        uint32_t *parsed) {
    char text[11];
    if (len == 0 || len >= sizeof(text) || memchr(value, '\0', len) != NULL) {
        return false;
    }
    memcpy(text, value, len);
    text[len] = '\0';
    switch (def->type) {
    case TYPE_BOOL:
        if (strcmp(text, "on") == 0) {
            *parsed = true;
            return true;
        }
        if (strcmp(text, "off") == 0) {
            *parsed = false;
            return true;
        }
        return false;
    case TYPE_UINT: {
        unsigned long n;
        if ((len > 1 && text[0] == '0') || cli_parse_uint(text, def->min, def->max, &n) != CLI_OK) {
            return false;
        }
        *parsed = (uint32_t)n;
        return true;
    }
    case TYPE_LOG_LEVEL: {
        enum log_level level;
        if (!log_level_parse(text, &level)) {
            return false;
        }
        *parsed = (uint32_t)level;
        return true;
    }
    }
    return false;
}

static void warn_no_auth(void) {
    log_emit_required_warning("no-auth is enabled on a non-loopback SOCKS listener");
}

enum settings_result settings_set(struct settings *s, enum setting_id id, const char *value,
                                  size_t len) {
    if ((unsigned)id >= SETTING_COUNT) {
        return SETTINGS_UNKNOWN;
    }
    uint32_t parsed;
    if (!parse_value(&definitions[id], value, len, &parsed)) {
        return SETTINGS_INVALID;
    }

    const uint32_t previous = s->value[id];
    s->value[id] = parsed;
    if (id == SETTING_LOG_LEVEL) {
        log_set_level((enum log_level)parsed);
    } else if (id == SETTING_NO_AUTH && !previous && parsed && s->socks_nonloopback) {
        warn_no_auth();
    }
    return SETTINGS_OK;
}

size_t settings_render(const struct settings *s, enum setting_id id, char out[SETTINGS_VALUE_MAX]) {
    if ((unsigned)id >= SETTING_COUNT) {
        out[0] = '\0';
        return 0;
    }

    const uint32_t value = s->value[id];
    int len;
    switch (definitions[id].type) {
    case TYPE_BOOL:
        len = snprintf(out, SETTINGS_VALUE_MAX, "%s", value ? "on" : "off");
        break;
    case TYPE_UINT:
        len = snprintf(out, SETTINGS_VALUE_MAX, "%" PRIu32, value);
        break;
    case TYPE_LOG_LEVEL:
        len = snprintf(out, SETTINGS_VALUE_MAX, "%s", log_level_name((enum log_level)value));
        break;
    default:
        len = -1;
        break;
    }
    if (len < 0 || len >= SETTINGS_VALUE_MAX) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)len;
}

bool settings_bool(const struct settings *s, enum setting_id id) {
    return (unsigned)id < SETTING_COUNT && definitions[id].type == TYPE_BOOL && s->value[id] != 0;
}

uint32_t settings_uint(const struct settings *s, enum setting_id id) {
    return (unsigned)id < SETTING_COUNT && definitions[id].type != TYPE_BOOL ? s->value[id] : 0;
}

void settings_set_socks_nonloopback(struct settings *s, bool nonloopback) {
    const bool was_nonloopback = s->socks_nonloopback;
    s->socks_nonloopback = nonloopback;
    if (!was_nonloopback && nonloopback && settings_bool(s, SETTING_NO_AUTH)) {
        warn_no_auth();
    }
}
