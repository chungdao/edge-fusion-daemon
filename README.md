# edge-fusion-daemon

[![CI](https://github.com/chungdao/edge-fusion-daemon/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/chungdao/edge-fusion-daemon/actions/workflows/ci.yml)

A lightweight, production-oriented **C++17 Linux Edge Sensor-Fusion & Telemetry Daemon** paired with a **Go Fleet Telemetry Collector**.

Built to demonstrate real-world edge systems engineering patterns:
- **Deterministic Memory Management:** Bounded, thread-safe ring buffers (`RingBuffer<T>`) enforcing explicit backpressure and drop counters instead of unbounded heap growth.
- **Asynchronous Multi-Sensor Ingestion:** Independent producer threads simulating LiDAR (10 Hz) and Camera (30 Hz) object detections with realistic jitter.
- **Time-Synchronized Sensor Fusion:** Sliding time-window alignment (`±25 ms`) and spatial association (Euclidean distance) to fuse multi-modal detections and detect stopped-vehicle anomalies in active lanes.
- **Linux Edge Observability & Lifecycle:** Native `/proc/self/statm` RSS memory tracking, frame-drop metrics, graceful `SIGINT`/`SIGTERM` shutdown, and a `systemd` watchdog service unit.
- **Edge-to-Fleet Telemetry:** Low-overhead UDP telemetry streaming from C++ to a Go collector exposing a `/healthz` HTTP endpoint.

---

## Repository Structure

```text
edge-fusion-daemon/
├── CMakeLists.txt
├── Dockerfile
├── deploy/
│   └── edge-fusion.service      # systemd unit with WatchdogSec & restart policies
├── proto/
│   └── telemetry.proto          # Protobuf schema for production gRPC/MQTT upgrade
├── src/
│   ├── ring_buffer.hpp          # Thread-safe bounded ring buffer with drop metrics
│   ├── sensor_types.hpp         # LiDAR, Camera, FusedTrack & Health data models
│   ├── fusion_engine.hpp        # Timestamp synchronization & anomaly detection
│   ├── fusion_engine.cpp
│   ├── sys_monitor.hpp          # Linux /proc RSS memory & uptime reader
│   ├── sys_monitor.cpp
│   └── main.cpp                 # Signal handling, producer/consumer threads & UDP IPC
├── tests/
│   └── fusion_test.cpp          # Unit tests for ring buffer, time-sync & fusion
└── go-collector/
    └── main.go                  # Go telemetry receiver & /healthz HTTP server
```

---

## Quick Start (Build & Test)

### 1. Build C++ Daemon & Run Unit Tests
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### 2. Run the Go Telemetry Collector (Terminal 1)
```bash
cd go-collector
go run main.go
```
Check health endpoint:
```bash
curl http://localhost:8080/healthz
```

### 3. Run the C++ Edge Fusion Daemon (Terminal 2)
```bash
./build/edge_fusion_daemon
```
Stop gracefully with `Ctrl+C` (`SIGINT`) or `kill -TERM <pid>`.

### 4. Container Build
```bash
docker build -t edge-fusion-daemon:latest .
docker run --rm edge-fusion-daemon:latest
```

---

## Design Trade-Offs & Production Notes

1. **Bounded Ring Buffers (`drop_oldest` vs. blocking):** On a real-time sensor pipeline, blocking a hardware driver thread causes hardware FIFO overflows. Dropping the oldest unprocessed frame while incrementing an atomic `dropped_frames` telemetry counter keeps latency predictable and exposes sensor/CPU saturation remotely.
2. **Timestamp Alignment Window:** LiDAR and camera hardware clocks experience jitter. Matching frames within a configurable tolerance (`25 ms`) balances association accuracy against end-to-end pipeline latency.
3. **IPC Transport:** This reference implementation uses non-blocking localhost UDP datagrams to keep the repository zero-dependency and fast to build, while `proto/telemetry.proto` defines the schema for migrating to gRPC or MQTT over TLS in fleet deployments.
