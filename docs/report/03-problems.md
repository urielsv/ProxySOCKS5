# 3. Problems found during design and implementation

This section will record the problems met while designing and implementing the proxy, what was tried, and the decision that stuck: defects in the course material, partial writes, blocking name resolution, lingering close, half-close and deadlines. Each one cites its ADR.

![One selector thread and the resolver pool](../diagrams/export/event-loop.png){width=95%}

![Operational log ring and its drain](../diagrams/export/log-ring.png){width=95%}
