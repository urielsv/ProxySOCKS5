/* Derived from
 * reference/course-material/parches/0007-selector.c-un-muliplexor-de-entrada-salida.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "core/resolver.h"

#include "common/log.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

enum job_state { JOB_FREE, JOB_QUEUED, JOB_RUNNING, JOB_DONE, JOB_READY };

struct job {
    enum job_state state;
    uint32_t generation;
    uint32_t next_free;
    bool cancelled;
    selector_id owner;
    char host[256];
    char port[6];
    struct timespec submitted;
    struct resolver_result result;
};

struct index_ring {
    uint32_t *indices;
    size_t capacity, head, count;
};

/* pthread mutex and cond calls are cast to void: default objects used correctly cannot fail. */
struct resolver {
    fd_selector selector;
    resolver_lookup_fn lookup;
    struct job *jobs;
    size_t slots, queue_limit;
    uint32_t free_head;
    struct index_ring work, completed;
    uint32_t *batch;
    pthread_t *threads;
    unsigned started;
    pthread_mutex_t mutex;
    pthread_cond_t work_ready;
    bool mutex_ready, condition_ready, attached, stopping, draining, destroy_pending;
};

static void push(struct index_ring *ring, uint32_t slot) {
    ring->indices[(ring->head + ring->count) % ring->capacity] = slot;
    ring->count++;
}

static uint32_t pop(struct index_ring *ring) {
    const uint32_t slot = ring->indices[ring->head];
    ring->head = (ring->head + 1) % ring->capacity;
    ring->count--;
    return slot;
}

static void remove_queued(struct index_ring *ring, uint32_t slot) {
    size_t kept = 0;
    for (size_t i = 0; i < ring->count; i++) {
        const uint32_t current = ring->indices[(ring->head + i) % ring->capacity];
        if (current != slot) {
            ring->indices[(ring->head + kept++) % ring->capacity] = current;
        }
    }
    ring->count = kept;
}

static uint32_t latency_ms(const struct timespec *submitted) {
    struct timespec finished;
    if (clock_gettime(CLOCK_MONOTONIC, &finished) < 0) {
        return 0;
    }
    const int64_t seconds = (int64_t)finished.tv_sec - (int64_t)submitted->tv_sec;
    if (seconds > UINT32_MAX / 1000 + 1) {
        return UINT32_MAX;
    }
    const int64_t ns = seconds * INT64_C(1000000000) + finished.tv_nsec - submitted->tv_nsec;
    const int64_t ms = ns / INT64_C(1000000);
    return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

static void free_addresses(struct addrinfo *addrs) {
    if (addrs != NULL) {
        freeaddrinfo(addrs);
    }
}

/* Generation 0 is reserved so a zero-initialized resolver_job_id never names a job. */
static uint32_t next_generation(uint32_t generation) {
    return generation == UINT32_MAX ? 1 : generation + 1;
}

static struct addrinfo *release_job(struct resolver *r, uint32_t index) {
    struct job *job = &r->jobs[index];
    struct addrinfo *addrs = job->result.addrs;
    *job = (struct job){.generation = next_generation(job->generation), .next_free = r->free_head};
    r->free_head = index;
    return addrs;
}

static struct job *find_job(struct resolver *r, resolver_job_id id) {
    if (id.slot >= r->slots) {
        return NULL;
    }
    struct job *job = &r->jobs[id.slot];
    return job->state != JOB_FREE && job->generation == id.gen ? job : NULL;
}

static void *run_worker(void *context) {
    struct resolver *r = context;
    const struct addrinfo hints = {
        .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICSERV};

    (void)pthread_mutex_lock(&r->mutex);
    for (;;) {
        while (r->work.count == 0 && !r->stopping) {
            (void)pthread_cond_wait(&r->work_ready, &r->mutex);
        }
        if (r->stopping) {
            (void)pthread_mutex_unlock(&r->mutex);
            return NULL;
        }

        const uint32_t index = pop(&r->work);
        struct job *job = &r->jobs[index];
        job->state = JOB_RUNNING;
        (void)pthread_mutex_unlock(&r->mutex);

        struct resolver_result result = {0};
        result.gai_error = r->lookup(job->host, job->port, &hints, &result.addrs);
        result.sys_errno = result.gai_error == EAI_SYSTEM ? errno : 0;
        result.latency_ms = latency_ms(&job->submitted);

        (void)pthread_mutex_lock(&r->mutex);
        job->result = result;
        job->state = JOB_DONE;
        push(&r->completed, index);
        (void)pthread_mutex_unlock(&r->mutex);
        selector_wake(r->selector);
        (void)pthread_mutex_lock(&r->mutex);
    }
}

static void complete_job(struct resolver *r, uint32_t index) {
    (void)pthread_mutex_lock(&r->mutex);
    struct job *job = &r->jobs[index];
    if (job->cancelled) {
        struct addrinfo *addrs = release_job(r, index);
        (void)pthread_mutex_unlock(&r->mutex);
        free_addresses(addrs);
        return;
    }
    const selector_id owner = job->owner;
    const resolver_job_id id = {.slot = index, .gen = job->generation};
    job->state = JOB_READY;
    (void)pthread_mutex_unlock(&r->mutex);

    const selector_status notified = selector_notify_block(r->selector, owner);
    if (notified == SELECTOR_STALE) {
        log_emit(LOG_LEVEL_WARN, "resolver result belongs to stale descriptor %d", owner.fd);
    } else if (notified == SELECTOR_IARGS) {
        log_emit(LOG_LEVEL_WARN, "resolver result for descriptor %d discarded: no block handler",
                 owner.fd);
    }

    (void)pthread_mutex_lock(&r->mutex);
    job = find_job(r, id);
    struct addrinfo *discarded = job != NULL ? release_job(r, index) : NULL;
    (void)pthread_mutex_unlock(&r->mutex);
    free_addresses(discarded);
}

static void drain_completed(void *context) {
    struct resolver *r = context;
    (void)pthread_mutex_lock(&r->mutex);
    const size_t count = r->completed.count;
    for (size_t i = 0; i < count; i++) {
        r->batch[i] = pop(&r->completed);
    }
    (void)pthread_mutex_unlock(&r->mutex);

    r->draining = true;
    for (size_t i = 0; i < count && !r->destroy_pending; i++) {
        complete_job(r, r->batch[i]);
    }
    r->draining = false;
    if (r->destroy_pending) {
        resolver_destroy(r);
    }
}

static bool start_workers(struct resolver *r, unsigned workers) {
    sigset_t all, previous;
    if (sigfillset(&all) < 0 || pthread_sigmask(SIG_SETMASK, &all, &previous) != 0) {
        return false;
    }
    while (r->started < workers &&
           pthread_create(&r->threads[r->started], NULL, run_worker, r) == 0) {
        r->started++;
    }
    const int restored = pthread_sigmask(SIG_SETMASK, &previous, NULL);
    if (restored != 0) {
        log_emit(LOG_LEVEL_ERROR, "resolver could not restore the signal mask: %s",
                 strerror(restored));
    }
    return restored == 0 && r->started == workers;
}

struct resolver *resolver_new(fd_selector s, const struct resolver_config *cfg) {
    const unsigned workers = cfg == NULL ? 16 : cfg->workers;
    const unsigned queue = cfg == NULL ? 1024 : cfg->queue_capacity;
    const uint64_t slots = (uint64_t)workers + queue;
    if (s == NULL || workers == 0 || queue == 0 || slots > UINT32_MAX ||
        slots > SIZE_MAX / sizeof(struct job) || slots > SIZE_MAX / sizeof(uint32_t) ||
        (uint64_t)workers * sizeof(pthread_t) > SIZE_MAX) {
        return NULL;
    }

    struct resolver *r = calloc(1, sizeof *r);
    if (r == NULL) {
        return NULL;
    }
    r->selector = s;
    r->lookup = cfg != NULL && cfg->lookup != NULL ? cfg->lookup : getaddrinfo;
    r->slots = (size_t)slots;
    r->queue_limit = queue;
    r->work.capacity = r->completed.capacity = r->slots;
    r->jobs = calloc(r->slots, sizeof *r->jobs);
    r->work.indices = calloc(r->slots, sizeof *r->work.indices);
    r->completed.indices = calloc(r->slots, sizeof *r->completed.indices);
    r->batch = calloc(r->slots, sizeof *r->batch);
    r->threads = calloc(workers, sizeof *r->threads);
    if (r->jobs == NULL || r->work.indices == NULL || r->completed.indices == NULL ||
        r->batch == NULL || r->threads == NULL || pthread_mutex_init(&r->mutex, NULL) != 0) {
        resolver_destroy(r);
        return NULL;
    }
    r->mutex_ready = true;
    if (pthread_cond_init(&r->work_ready, NULL) != 0) {
        resolver_destroy(r);
        return NULL;
    }
    r->condition_ready = true;
    for (size_t i = 0; i < r->slots; i++) {
        r->jobs[i].generation = 1;
        r->jobs[i].next_free = (uint32_t)(i + 1);
    }
    if (!start_workers(r, workers) ||
        selector_set_wake_handler(s, drain_completed, r) != SELECTOR_SUCCESS) {
        resolver_destroy(r);
        return NULL;
    }
    r->attached = true;
    return r;
}

void resolver_destroy(struct resolver *r) {
    if (r == NULL) {
        return;
    }
    if (r->started != 0) {
        (void)pthread_mutex_lock(&r->mutex);
        r->stopping = true;
        (void)pthread_cond_broadcast(&r->work_ready);
        (void)pthread_mutex_unlock(&r->mutex);
    }
    if (r->draining) {
        /* A block callback can request shutdown while we still own its batch. */
        r->destroy_pending = true;
        return;
    }
    if (r->attached) {
        (void)selector_set_wake_handler(r->selector, NULL, NULL);
    }
    if (r->started != 0) {
        /* Can stall the loop for the slowest pending getaddrinfo; allowed at shutdown (FR-012). */
        for (unsigned i = 0; i < r->started; i++) {
            (void)pthread_join(r->threads[i], NULL);
        }
    }
    if (r->jobs != NULL) {
        for (size_t i = 0; i < r->slots; i++) {
            free_addresses(r->jobs[i].result.addrs);
        }
    }
    if (r->condition_ready) {
        (void)pthread_cond_destroy(&r->work_ready);
    }
    if (r->mutex_ready) {
        (void)pthread_mutex_destroy(&r->mutex);
    }
    free(r->threads);
    free(r->batch);
    free(r->completed.indices);
    free(r->work.indices);
    free(r->jobs);
    free(r);
}

enum resolver_status resolver_submit(struct resolver *r, const char *host, uint16_t port,
                                     selector_id owner, resolver_job_id *out) {
    if (r == NULL || host == NULL || out == NULL || owner.fd < 0) {
        return RESOLVER_IARGS;
    }
    const size_t length = strnlen(host, sizeof r->jobs[0].host);
    if (length == 0 || length == sizeof r->jobs[0].host) {
        return RESOLVER_IARGS;
    }
    char service[sizeof r->jobs[0].port];
    const int formatted = snprintf(service, sizeof service, "%u", (unsigned)port);
    if (formatted < 0 || (size_t)formatted >= sizeof service) {
        return RESOLVER_IARGS;
    }
    struct timespec submitted;
    if (clock_gettime(CLOCK_MONOTONIC, &submitted) < 0) {
        /* Not the caller's fault; FULL makes the session reply 0x01 like any lack of capacity. */
        return RESOLVER_FULL;
    }

    (void)pthread_mutex_lock(&r->mutex);
    if (r->stopping || r->work.count >= r->queue_limit || r->free_head >= r->slots) {
        (void)pthread_mutex_unlock(&r->mutex);
        return RESOLVER_FULL;
    }

    const uint32_t index = r->free_head;
    struct job *job = &r->jobs[index];
    r->free_head = job->next_free;
    job->state = JOB_QUEUED;
    job->owner = owner;
    job->submitted = submitted;
    memcpy(job->host, host, length + 1);
    memcpy(job->port, service, (size_t)formatted + 1);
    *out = (resolver_job_id){.slot = index, .gen = job->generation};
    push(&r->work, index);
    (void)pthread_cond_signal(&r->work_ready);
    (void)pthread_mutex_unlock(&r->mutex);
    return RESOLVER_OK;
}

enum resolver_status resolver_take(struct resolver *r, resolver_job_id id,
                                   struct resolver_result *out) {
    if (r == NULL || out == NULL) {
        return RESOLVER_IARGS;
    }
    (void)pthread_mutex_lock(&r->mutex);
    struct job *job = find_job(r, id);
    if (job == NULL || job->state != JOB_READY) {
        (void)pthread_mutex_unlock(&r->mutex);
        return RESOLVER_STALE;
    }

    *out = job->result;
    (void)release_job(r, id.slot);
    (void)pthread_mutex_unlock(&r->mutex);
    return RESOLVER_OK;
}

enum resolver_status resolver_cancel(struct resolver *r, resolver_job_id id) {
    if (r == NULL) {
        return RESOLVER_IARGS;
    }
    (void)pthread_mutex_lock(&r->mutex);
    struct job *job = find_job(r, id);
    if (job == NULL || job->cancelled || job->state == JOB_READY) {
        (void)pthread_mutex_unlock(&r->mutex);
        return RESOLVER_STALE;
    }
    if (job->state == JOB_QUEUED) {
        remove_queued(&r->work, id.slot);
        (void)release_job(r, id.slot);
    } else {
        job->cancelled = true;
    }
    (void)pthread_mutex_unlock(&r->mutex);
    return RESOLVER_OK;
}
