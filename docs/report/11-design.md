# 11. Design document (architecture)

The server is layered so that dependencies point downward: common helpers, the event-loop core, and the SOCKS, access and management code. Name resolution runs on a bounded pool, access records are drained by the selector, and a session is a state machine with a deadline per phase. The module index below is the list of architecture decisions.

```{.include drop-title=true}
docs/adr/README.md
```

![Architecture layers of SOCKS5](../diagrams/export/architecture-layers.png){width=95%}

![One selector thread and the resolver pool](../diagrams/export/event-loop.png){width=95%}

![SOCKS5 session state machine](../diagrams/export/session-state-machine.png){width=95%}

![Module layers of the event-loop core](../diagrams/export/event-loop-layers.png){width=95%}

![One selector_select iteration](../diagrams/export/selector-dispatch.png){width=95%}

![Resolver job lifecycle](../diagrams/export/resolver-job-lifecycle.png){width=95%}

![Waking the selector through the self-pipe](../diagrams/export/self-pipe-wake.png){width=95%}
