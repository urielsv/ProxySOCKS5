# One image for every lab service (0006 criteria 41-46, NFR-022, ADR-0016).
FROM ubuntu:24.04 AS base
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential pkg-config check libsubunit-dev gdb gdbserver valgrind heaptrack \
      linux-tools-generic golang-go python3 iproute2 procps curl ca-certificates \
    && rm -rf /var/lib/apt/lists/*
# Pinned commit of brendangregg/FlameGraph. Profiling (0006/T12) runs the scripts from here.
ARG FLAMEGRAPH_REF=41fee1f99f9276008b7cd112fca19dc3ea84ac32
ADD https://github.com/brendangregg/FlameGraph/archive/${FLAMEGRAPH_REF}.tar.gz /opt/FlameGraph.tar.gz
RUN mkdir -p /opt/FlameGraph \
    && tar -xzf /opt/FlameGraph.tar.gz -C /opt/FlameGraph --strip-components=1 \
    && rm /opt/FlameGraph.tar.gz

FROM base AS lab
ARG PROFILE=release
ARG GIT_COMMIT=unknown
LABEL org.opencontainers.image.revision="${GIT_COMMIT}"
COPY . /src
RUN make -C /src PROFILE=${PROFILE} all \
    && cp /src/bin/socks5d /src/bin/socks5ctl /usr/local/bin/ \
    && cd /src/tools && go build -o /usr/local/bin/ ./loadgen ./mocks ./mockdns
WORKDIR /src
