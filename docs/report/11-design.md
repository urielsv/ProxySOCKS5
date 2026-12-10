# 11. Design document (architecture)

The server is layered so that dependencies point downward: common helpers, the event-loop core, and the SOCKS, access and management code. Name resolution runs on a bounded pool, access records are drained by the selector, and a session is a state machine with a deadline per phase. The module index below is the list of architecture decisions. Diagrams of the layers, the event loop and the session machine are added with the diagram pipeline.

```{.include drop-title=true}
docs/adr/README.md
```
