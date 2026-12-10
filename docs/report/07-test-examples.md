# 7. Test examples

Tests sit at the module seams (`check`), in the conformance suite, in the curl and `socks5ctl` end-to-end cases, under the sanitizers, and in the stress runner. The lab deployment below shows where the demo and load tools run.

![Docker Compose lab deployment](../diagrams/export/lab-deployment.png){width=95%}

## SOCKS5 demo examples

The demo uses a local HTTP server and asks SOCKS5 to resolve the hostname.
The proxy permits loopback destinations for this demo.

The first request authenticates and reaches the HTTP server.

```{.include as=text}
docs/report/examples/curl-socks5h.txt
```

A wrong password stops the request during authentication.

```{.include as=text}
docs/report/examples/curl-bad-password.txt
```

With valid credentials, a destination whose port has no listener returns
SOCKS5 reply `0x05` (connection refused).

```{.include as=text}
docs/report/examples/curl-refused.txt
```
