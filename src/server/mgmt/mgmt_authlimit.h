#ifndef PROXYSOCKS5_MGMT_AUTHLIMIT_H
#define PROXYSOCKS5_MGMT_AUTHLIMIT_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/socket.h>

#define MGMT_AUTHLIMIT_SLOTS     64
#define MGMT_AUTHLIMIT_HISTORY   10 /* caps the delay at 10 units (criterion 22) */
#define MGMT_AUTHLIMIT_WINDOW_MS 60000u

struct mgmt_authlimit_slot {
    bool used;
    uint8_t family;      /* AF_INET or AF_INET6 */
    uint8_t addr[16];    /* IPv4-mapped IPv6 stored as IPv4 */
    uint8_t count, head; /* ring of failure times */
    uint64_t fail_ms[MGMT_AUTHLIMIT_HISTORY];
};

struct mgmt_authlimit {
    struct mgmt_authlimit_slot slot[MGMT_AUTHLIMIT_SLOTS];
};

void mgmt_authlimit_init(struct mgmt_authlimit *limit);
/* Records a failure. Returns how many earlier failures from addr fall inside the window. */
unsigned mgmt_authlimit_fail(struct mgmt_authlimit *limit, const struct sockaddr *addr,
                             uint64_t now_ms);

#endif
