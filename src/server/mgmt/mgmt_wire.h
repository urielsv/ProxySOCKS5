#ifndef PROXYSOCKS5_MGMT_WIRE_H
#define PROXYSOCKS5_MGMT_WIRE_H

#include "common/buffer.h"
#include "server/mgmt/mgmt_commands.h"

#include <stdbool.h>
#include <stddef.h>

/* Each appends to out and returns false, writing nothing, when out lacks room. */
bool mgmt_wire_greeting(buffer *out);
bool mgmt_wire_status(buffer *out, const struct mgmt_reply *reply);
bool mgmt_wire_body_line(buffer *out, const char *line, size_t len);
bool mgmt_wire_body_end(buffer *out);

#endif
