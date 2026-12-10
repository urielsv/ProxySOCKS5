# 2. Detailed description of the protocols and applications

`socks5d` is a SOCKS5 server that accepts CONNECT only, methods `00` and `02`, and address types `01`, `03` and `04`. It tries each resolved address in order and refuses a loopback destination unless an administrator allows it. `socks5ctl` is the client for the management protocol below.

```{.include drop-title=true}
docs/rfc/s5mp-v1.md
```

![SOCKS5 CONNECT by hostname](../diagrams/export/connect-request-sequence.png){width=95%}

![SOCKS5 session state machine](../diagrams/export/session-state-machine.png){width=95%}

![Management session lifecycle](../diagrams/export/mgmt-session-lifecycle.png){width=95%}

![S5MP commands and replies](../diagrams/export/s5mp-message-examples.png){width=95%}

![Life of one SOCKS5 CONNECT request](../diagrams/export/life-of-a-request.png){width=95%}
