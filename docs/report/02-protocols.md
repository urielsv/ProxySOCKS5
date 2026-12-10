# 2. Detailed description of the protocols and applications

`socks5d` is a SOCKS5 server that accepts CONNECT only, methods `00` and `02`, and address types `01`, `03` and `04`. It tries each resolved address in order and refuses a loopback destination unless an administrator allows it. `socks5ctl` is the client for the management protocol below. Diagrams for this section are added with the diagram pipeline.

```{.include drop-title=true}
docs/rfc/s5mp-v1.md
```
