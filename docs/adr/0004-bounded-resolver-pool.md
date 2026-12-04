# Name resolution runs on a bounded worker pool off the event loop

Domain-name destinations are resolved with blocking `getaddrinfo()` on a fixed pool of worker threads. Jobs enter a bounded queue; results go to a completion queue and the selector is woken through its self-pipe (ADR-0003). Each job carries a cancellation flag so a session that closes mid-resolution never receives a result.

`getaddrinfo()` can block for seconds (an unreachable DNS server costs 5 s per retry). Calling it on the event loop would freeze every session at once and fail the non-blocking condition (C-005). Threads used only for name resolution are allowed: the course material's own selector does exactly that.

## Considered options

- **One detached thread per lookup (the course material).** 500 sessions using domain names create 500 threads. Shutdown cannot join them, and a result can arrive for a session that was already freed (use-after-free).
- **Bounded pool (chosen).** Fixed memory and thread count, clean shutdown by joining workers, the disconnect race closed by the cancellation flag, and a full queue answered with reply `0x01` (NFR-012).
- **`getaddrinfo_a()`.** glibc only, absent on macOS, and implemented with threads anyway.
- **Our own non-blocking DNS client over UDP.** Fully event-driven, but requires the DNS wire format, `resolv.conf`, `/etc/hosts`, search domains, A and AAAA queries, retries and TCP fallback: a project of its own and a large bug surface.
- **c-ares.** Mature, but needs staff approval (C-003) and adds a dependency for about 200 lines of our own code.

## Consequences

- Pool size and queue length are settings; the defaults are chosen from stress results.
- Name-resolution latency is exposed as a metric (FR-021).
- The pool is the only multithreaded code; it is tested under ThreadSanitizer (`make tsan`).
