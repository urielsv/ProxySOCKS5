/* C-001: exercise public headers in separate translation units. */
#include "common/util.h"

#include "common/buffer.h"
#include "common/cli.h"
#include "common/log.h"
#include "common/netutil.h"
#include "common/parser.h"
#include "core/logsink.h"
#include "core/resolver.h"
#include "core/selector.h"
#include "core/stm.h"

#include <stdlib.h>

bool link_b_buffer_usable(void);

int main(void) {
    buffer b;
    uint8_t storage[1];
    return buffer_init(&b, ARRAY_LEN(storage), storage) && link_b_buffer_usable() ? EXIT_SUCCESS
                                                                                  : EXIT_FAILURE;
}
