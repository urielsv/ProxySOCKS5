FROM ubuntu:24.04 AS lab
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      build-essential pkg-config check libsubunit-dev gdb gdbserver valgrind heaptrack \
      linux-tools-generic golang-go python3 iproute2 procps curl ca-certificates perl \
    && rm -rf /var/lib/apt/lists/*
RUN perf_path="$(find -L /usr/lib/linux-tools -type f -name perf -print -quit)" \
    && test -n "$perf_path" && ln -s "$perf_path" /usr/local/bin/perf

# ADR-0016: use a fixed upstream FlameGraph revision for repeatable reports.
ARG FLAMEGRAPH_REF=41fee1f99f9276008b7cd112fca19dc3ea84ac32
RUN mkdir /opt/FlameGraph \
    && curl -fsSLo /tmp/flamegraph.tar.gz "https://codeload.github.com/brendangregg/FlameGraph/tar.gz/${FLAMEGRAPH_REF}" \
    && tar -xzf /tmp/flamegraph.tar.gz --strip-components=1 -C /opt/FlameGraph \
    && rm /tmp/flamegraph.tar.gz

ARG PROFILE=release
ARG GIT_COMMIT=unknown
LABEL org.opencontainers.image.revision=$GIT_COMMIT
ENV LAB_BUILD_PROFILE=$PROFILE LAB_GIT_COMMIT=$GIT_COMMIT
WORKDIR /src
COPY . .
# .git is outside the image build context, so there are no hooks to install.
RUN make -o hooks -j"$(nproc)" PROFILE="$LAB_BUILD_PROFILE" \
    && cd tools && go build -o /usr/local/bin/ ./loadgen ./mocks ./mockdns
ENV PATH="/src/bin:/opt/FlameGraph:${PATH}"
