/* C-001: exercise public headers in separate translation units. */
#include "common/buffer.h"
#include "common/log.h"
#include "core/logsink.h"
#include "core/resolver.h"
#include "core/selector.h"
#include "core/stm.h"

#include "common/cli.h"
#include "common/netutil.h"
#include "common/parser.h"
#include "common/util.h"

bool link_b_buffer_usable(void) {
    buffer b;
    uint8_t storage[1];
    return buffer_init(&b, ARRAY_LEN(storage), storage) && buffer_can_write(&b);
}
