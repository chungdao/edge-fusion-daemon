FROM ubuntu:24.04 AS builder
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY CMakeLists.txt .
COPY src ./src
COPY tests ./tests
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && \
    cmake --build build -j && \
    ctest --test-dir build --output-on-failure

FROM ubuntu:24.04
COPY --from=builder /app/build/edge_fusion_daemon /usr/local/bin/edge_fusion_daemon
ENTRYPOINT ["/usr/local/bin/edge_fusion_daemon"]
