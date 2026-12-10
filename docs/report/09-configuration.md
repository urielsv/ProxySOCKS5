# 9. Configuration instructions

Users, settings and counters live in memory only. Set the initial users and
administrator when starting the server.

```{.include section="Running" shift=1}
README.md
```

## Settings and defaults

The `user` role authenticates SOCKS traffic. The `admin` role can also use
S5MP. SOCKS username and password authentication is required by default.
Management listens on loopback by default. Use `socks5ctl GET`, `SET` and
`SETTINGS` to inspect and change settings during a run. Restarting the server
restores the defaults and seeds only the accounts specified at startup.

```{.include section="6. Settings"}
docs/rfc/s5mp-v1.md
```
