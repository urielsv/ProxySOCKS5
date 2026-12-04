# One user store with roles, isolated and hardened

SOCKS users and administrators live in one user store; each user has a role, `user` or `admin`. Only admins can open management sessions; admins can also use the proxy. The first admin comes from a dedicated command-line option, adjusted once the course staff's arguments document is published (BR-010).

One store means one implementation of validation, hashing and listing, and one place to answer "who is this person". The security rules below keep the shared store from becoming a shared weakness.

## Security rules

- **Loopback by default.** The management protocol binds to `127.0.0.1`; binding elsewhere prints a startup warning because the protocol is plaintext (ADR-0006).
- **Hashed passwords.** Stored as salted SHA-256, compared in constant time, never echoed by `list`, never written to any log. SHA-256 is our own implementation (about 150 lines) verified against the NIST test vectors, so no library approval is needed.
- **Validated input.** Usernames and passwords are 1–255 bytes (RFC 1929). Usernames are printable ASCII without spaces, `:` or control characters, so they cannot inject lines into access records or management replies (NFR-013).
- **Brute-force limits.** A management session closes after N failed authentications (default 3) and later attempts from that address are delayed; failures feed a metric (NFR-014).
- **Admin invariants.** The last admin cannot be deleted or demoted; an admin cannot delete themselves (FR-033).
- **Revocation.** Deleting a user closes their open sessions by default (FR-032).
- **Isolation.** Management sessions and SOCKS sessions share no buffers or per-connection state, and every management reply goes through the same non-blocking path, so a management client cannot stall relaying (NFR-015).

## Considered options

- **Separate admin credential set with its own option.** Clear separation, but two stores to validate and secure, and the role model becomes implicit.
- **Plaintext passwords in memory.** Simpler, but any memory dump, debug print or future `list` bug leaks every password; hashing is cheap.

## Consequences

- RFC 1929 sends passwords in cleartext over the SOCKS connection anyway; hashing protects the store, not the wire. This limitation goes in the report.
- Access records and management audit lines include the role.
