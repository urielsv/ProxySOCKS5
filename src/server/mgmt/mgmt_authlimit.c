#include "mgmt_authlimit.h"

#include <netinet/in.h>
#include <string.h>

void mgmt_authlimit_init(struct mgmt_authlimit *limit) {
    if (limit != NULL) {
        memset(limit, 0, sizeof(*limit));
    }
}

static bool ipv4_mapped(const struct in6_addr *addr, uint8_t out[4]) {
    static const uint8_t prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (memcmp(addr->s6_addr, prefix, sizeof prefix) != 0) {
        return false;
    }
    memcpy(out, addr->s6_addr + 12, 4);
    return true;
}

/* Copies the address key. IPv4-mapped IPv6 collapses to the IPv4 form so both share a slot. */
static bool address_key(const struct sockaddr *addr, uint8_t *family, uint8_t out[16]) {
    memset(out, 0, 16);
    if (addr->sa_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)addr;
        memcpy(out, &v4->sin_addr, 4);
        *family = AF_INET;
        return true;
    }
    if (addr->sa_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)addr;
        uint8_t mapped[4];
        if (ipv4_mapped(&v6->sin6_addr, mapped)) {
            memcpy(out, mapped, 4);
            *family = AF_INET;
            return true;
        }
        memcpy(out, &v6->sin6_addr, 16);
        *family = AF_INET6;
        return true;
    }
    return false;
}

static unsigned in_window(const struct mgmt_authlimit_slot *slot, uint64_t now_ms) {
    unsigned count = 0;
    for (uint8_t i = 0; i < slot->count; i++) {
        uint64_t failed_at = slot->fail_ms[(slot->head + i) % MGMT_AUTHLIMIT_HISTORY];
        if (now_ms >= failed_at && now_ms - failed_at < MGMT_AUTHLIMIT_WINDOW_MS) {
            count++;
        }
    }
    return count;
}

static uint64_t newest_ms(const struct mgmt_authlimit_slot *slot) {
    uint8_t index = (uint8_t)((slot->head + slot->count - 1) % MGMT_AUTHLIMIT_HISTORY);
    return slot->fail_ms[index];
}

static void remember(struct mgmt_authlimit_slot *slot, uint64_t now_ms) {
    if (slot->count == MGMT_AUTHLIMIT_HISTORY) {
        slot->fail_ms[slot->head] = now_ms;
        slot->head = (uint8_t)((slot->head + 1) % MGMT_AUTHLIMIT_HISTORY);
        return;
    }
    uint8_t index = (uint8_t)((slot->head + slot->count) % MGMT_AUTHLIMIT_HISTORY);
    slot->fail_ms[index] = now_ms;
    slot->count++;
}

unsigned mgmt_authlimit_fail(struct mgmt_authlimit *limit, const struct sockaddr *addr,
                             uint64_t now_ms) {
    if (limit == NULL || addr == NULL) {
        return 0;
    }
    uint8_t family = 0;
    uint8_t key[16];
    if (!address_key(addr, &family, key)) {
        return 0;
    }

    struct mgmt_authlimit_slot *found = NULL;
    struct mgmt_authlimit_slot *free_slot = NULL;
    struct mgmt_authlimit_slot *oldest = NULL;
    for (size_t i = 0; i < MGMT_AUTHLIMIT_SLOTS; i++) {
        struct mgmt_authlimit_slot *candidate = &limit->slot[i];
        if (!candidate->used) {
            if (free_slot == NULL) {
                free_slot = candidate;
            }
            continue;
        }
        if (candidate->family == family && memcmp(candidate->addr, key, sizeof key) == 0) {
            found = candidate;
            break;
        }
        if (oldest == NULL || newest_ms(candidate) < newest_ms(oldest)) {
            oldest = candidate;
        }
    }

    if (found == NULL) {
        found = free_slot != NULL ? free_slot : oldest;
        if (found == NULL) {
            return 0;
        }
        memset(found, 0, sizeof(*found));
        found->used = true;
        found->family = family;
        memcpy(found->addr, key, sizeof key);
    }
    unsigned earlier = in_window(found, now_ms);
    remember(found, now_ms);
    return earlier;
}
