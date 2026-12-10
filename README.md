# edge-fusion-daemon

[![CI](https://github.com/chungdao/edge-fusion-daemon/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/chungdao/edge-fusion-daemon/actions/workflows/ci.yml)

A lightweight, production-oriented **C++17 Linux Edge Sensor-Fusion & Telemetry Daemon** paired with a **Go Fleet Telemetry Collector**.

Built to demonstrate real-world edge systems engineering patterns:
- **Deterministic Memory Management:** Bounded, thread-safe ring buffers (`RingBuffer<T>`) enforcing explicit backpressure and drop counters instead of unbounded heap growth.
- **Asynchronous Multi-Sensor Ingestion:** Independent producer threads simulating LiDAR (10 Hz) and Camera (30 Hz) object detections with realistic jitter.
- **Time-Synchronized Sensor Fusion:** Sliding time-window alignment (`±25 ms`) and spatial association (Euclidean distance) to fuse multi-modal detections and detect stopped-vehicle anomalies in active lanes.
- **Linux Edge Observability & Lifecycle:** Native `/proc/self/statm` RSS memory tracking, frame-drop metrics, graceful `SIGINT`/`SIGTERM` shutdown, and a `Type=notify` `systemd` unit whose watchdog pings (dependency-free `sd_notify`) are withheld if any worker thread stalls, so a hung pipeline is restarted automatically.
- **Edge-to-Fleet Telemetry:** Low-overhead UDP telemetry streaming from C++ to a Go collector exposing a `/healthz` HTTP endpoint.

---

## Architecture

```text
 ┌──────────────────── Edge unit (Linux) ─────────────────────┐
 │  edge_fusion_daemon  (systemd: edge-fusion.service)        │
 │                                                            │
 │  LiDAR thread 10 Hz ─► RingBuffer(32) ─┐                   │
 │                                        ├─► Fusion thread   │──UDP JSON──► go-collector
 │  Camera thread 30 Hz ─► RingBuffer(64) ┘   (±25 ms, ≤2 m)  │   :9090      ├─ logs [FLEET ALERT]
 │                                                            │              └─ HTTP :8080/healthz
 │  Main loop: 1 Hz health packet + sd_notify WATCHDOG=1      │
 └────────────────────────────────────────────────────────────┘
```

**Edge daemon (`src/`)**
- **Sensor input:** two producer threads simulate LiDAR and camera detections. Each writes into a fixed-size ring buffer that drops its oldest frame when full and counts the drops, so a slow consumer never blocks a sensor.
- **Fusion:** the fusion thread pairs a LiDAR frame with the freshest camera frame only if they are within 25 ms and 2 m of each other, and raises a **stopped-vehicle alert** when the fused speed is about zero.
- **Health:** once per second the main loop sends a health packet (uptime, memory use, dropped frames, fused track count). It pings the systemd watchdog only while all three worker threads are alive, so if one hangs, systemd restarts the daemon.

**Fleet collector (`go-collector/main.go`)**
- Listens for UDP on port 9090, logs a `[FLEET ALERT]` line for each stopped vehicle, keeps the latest health packet, and serves it on `GET /healthz`.

**Telemetry format:** one JSON object per UDP datagram.

```json
{"type":"track","object_id":101,"skew_ms":6,"x":24.15,"y":3.50,"speed_mps":0,"alert":true}
{"type":"health","uptime_sec":38,"rss_kb":4092,"lidar_dropped":0,"camera_dropped":0,"fused_total":294}
```

---

## Real-World Use Cases

This repository is a reference implementation with simulated sensors. The design it models is used in production edge systems.

### Primary scenario: stopped-vehicle detection on highways

Highway, tunnel and smart-city operators mount sensor units on poles, gantries and tunnel walls to detect incidents automatically. A vehicle stopped in a live lane is one of the most dangerous situations on a highway, because following traffic often hits it from behind. The sooner the traffic management center knows, the sooner it can show warnings on overhead signs, close the lane or dispatch help.

| In this repo | In a real deployment |
|---|---|
| LiDAR thread (10 Hz) | LiDAR or radar on the pole: accurate position and speed, works at night, but can't classify objects |
| Camera thread (30 Hz) | Traffic camera running an object detector: knows "this is a vehicle", but is weak at range and speed |
| Fusion (±25 ms, ≤2 m) | Combines both into "a vehicle at this position, not moving". Either sensor alone produces too many false alarms |
| Stopped-vehicle alert | Incident alarm sent to the traffic management center |
| Go collector + `/healthz` | Central system collecting alerts and unit health from hundreds of roadside units |
| systemd watchdog | Units sit in roadside cabinets far from technicians, so a hung unit must recover on its own |
| Drop-oldest ring buffers | Under CPU load, the system keeps the newest view of the road instead of building a backlog of stale frames |
| `validate_unit.sh` | Every unit is checked before it ships, because fixing a misconfigured unit on a pole needs a site visit and a lift truck |

### Other domains with the same pattern

The same structure (several sensors, time alignment, fusion, alerts, and health reporting to a fleet) appears in:

- **Autonomous vehicles and driver assistance:** LiDAR and camera fusion inside the vehicle under much tighter latency limits, with health reported to a fleet backend.
- **Warehouse and factory robots:** mobile robots fusing LiDAR and cameras for obstacle detection, monitored by fleet software.
- **Rail and level crossings:** detecting vehicles or obstacles stuck on the tracks.
- **Ports, airports and mines:** tracking vehicles and equipment in restricted zones.
- **Perimeter security:** confirming intrusions by cross-checking cameras against radar or LiDAR to cut false alarms.

### Lifecycle of an edge device

The repository covers each stage of a hardware unit's life in small form:

1. **On the device:** the fusion daemon processes sensor data in real time.
2. **Staying up in the field:** systemd and the watchdog restart the daemon automatically when it hangs or crashes.
3. **Before shipping:** `validate_unit.sh` confirms each unit is ready and produces a shipping record.
4. **After deployment:** the collector gives operators live alerts and health data.

---

## Repository Structure

```text
edge-fusion-daemon/
├── CMakeLists.txt
├── Dockerfile
├── deploy/
│   ├── edge-fusion.service      # systemd unit with WatchdogSec & restart policies
│   └── validate_unit.sh         # Pre-shipment device readiness check
├── proto/
│   └── telemetry.proto          # Protobuf schema for production gRPC/MQTT upgrade
├── src/
│   ├── ring_buffer.hpp          # Thread-safe bounded ring buffer with drop metrics
│   ├── sensor_types.hpp         # LiDAR, Camera, FusedTrack & Health data models
│   ├── fusion_engine.hpp        # Timestamp synchronization & anomaly detection
│   ├── fusion_engine.cpp
│   ├── sys_monitor.hpp          # Linux /proc RSS memory & uptime reader
│   ├── sys_monitor.cpp
│   ├── sd_notify.hpp            # Dependency-free systemd notify protocol (READY/WATCHDOG/STATUS)
│   ├── sd_notify.cpp
│   └── main.cpp                 # Signal handling, producer/consumer threads & UDP IPC
├── tests/
│   └── fusion_test.cpp          # Unit tests for ring buffer, time-sync, fusion & sd_notify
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

## Unit Provisioning & Pre-Shipment Validation

Each hardware unit should pass `deploy/validate_unit.sh` after imaging and before it ships to a customer. Install and run it on the device:

```bash
sudo install -m 755 build/edge_fusion_daemon /usr/local/bin/
sudo cp deploy/edge-fusion.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now edge-fusion.service

sudo deploy/validate_unit.sh --report /var/log/edge-fusion/validation-$(hostname).txt
```

Or run it from a bench workstation without copying the script to the device:

```bash
ssh unit-042 'sudo FLEET_HOSTS="fleet.example.com" bash -s -- --strict' < deploy/validate_unit.sh
```

| Section   | What is checked |
|-----------|-----------------|
| `network` | IPv4 default route, link state, gateway ping, optional `PING_TARGETS`, DNS for `FLEET_HOSTS`, TCP connect to `FLEET_TCP_ENDPOINTS` (`host:port`) |
| `memory`  | `/proc/meminfo` thresholds: `MemTotal`, `MemAvailable` (MB and %), swap usage, and headroom over the unit's `MemoryMax` |
| `systemd` | Unit loaded, binary present, enabled at boot, `active (running)`, uptime, restart-loop detection (`NRestarts` sampled across a window longer than `WatchdogSec`), cgroup memory against `MemoryMax`, recent `err` journal entries |
| `udp`     | Telemetry actually arriving on `127.0.0.1:9090`. If the Go collector is running, it checks that `/healthz` uptime moves forward between two reads. If not, it binds the port itself, captures a datagram, and checks the health packet fields and daemon RSS |

The script exits `0` when the unit is ready, `1` if any check fails, and `2` on a usage error. `--strict` also fails on warnings, and `--skip network,udp` skips the listed sections. Thresholds are set with environment variables (`MIN_MEM_TOTAL_MB`, `MIN_MEM_AVAIL_MB`, `MIN_MEM_AVAIL_PCT`, `MAX_RESTARTS`, `MAX_DAEMON_RSS_KB`, `TELEMETRY_PORT`, …); see the top of the script. The report begins with the hostname, `machine-id`, kernel, and OS so it can be stored as the shipping record for that unit.

---

## How People Interact With It

The daemon has no user interface. People work with it through the command line, systemd and the telemetry stream.

| Role | Goal | How |
|------|------|-----|
| **Developer** | Build, test and run locally | [Quick Start](#quick-start-build--test): build with CMake, run the collector and daemon in two terminals, watch the `[FUSED]` / `[ALERT]` output |
| **Provisioning / manufacturing** | Confirm a unit is ready to ship | [Pre-Shipment Validation](#unit-provisioning--pre-shipment-validation): install the unit, run `validate_unit.sh`, keep the report as the shipping record |
| **Field / support engineer** | Diagnose a deployed unit | systemd, the journal and the validator (below) |
| **Fleet operator** | Monitor units remotely | The collector's `/healthz` endpoint and alert log (below) |

### Operating a deployed unit

```bash
systemctl status edge-fusion        # live status, e.g. Status: "Fusing: tracks=294 rss=4092KiB"
journalctl -u edge-fusion -f        # alerts, thread-stall warnings, watchdog restarts
sudo systemctl restart edge-fusion  # restart; stop/start shut down gracefully via SIGTERM
sudo deploy/validate_unit.sh        # re-run the readiness checks at any time
```

If a worker thread hangs, the journal shows `fusion thread stalled; withholding watchdog ping`. systemd then reports `Watchdog timeout` and restarts the service within `WatchdogSec` (10 s).

### Monitoring from the fleet side

```bash
curl -s http://<collector-host>:8080/healthz
```
```json
{"alert_count":3,"edge_health":{"type":"health","uptime_sec":42,"rss_kb":4056,"fused_total":310},"status":"ok"}
```

- `alert_count`: stopped-vehicle alerts received since the collector started. Each one is also logged as `[FLEET ALERT] Stopped vehicle ID=...`.
- `edge_health`: the latest health packet from the unit. If `uptime_sec` stops increasing, the unit has stopped reporting. Nonzero `lidar_dropped` means the unit can't keep up with its sensors. Zero-valued fields are omitted.

---

## Design Trade-Offs & Production Notes

1. **Bounded Ring Buffers (`drop_oldest` vs. blocking):** On a real-time sensor pipeline, blocking a hardware driver thread causes hardware FIFO overflows. Dropping the oldest unprocessed frame while incrementing an atomic `dropped_frames` telemetry counter keeps latency predictable and exposes sensor/CPU saturation remotely.
2. **Timestamp Alignment Window:** LiDAR and camera hardware clocks experience jitter. Matching frames within a configurable tolerance (`25 ms`) balances association accuracy against end-to-end pipeline latency.
3. **IPC Transport:** This reference implementation uses non-blocking localhost UDP datagrams to keep the repository zero-dependency and fast to build, while `proto/telemetry.proto` defines the schema for migrating to gRPC or MQTT over TLS in fleet deployments.

---

## Current Limitations

- **Simulated sensors:** the LiDAR and camera threads generate synthetic detections (random jitter, a stopped vehicle every 15th LiDAR frame). There are no real sensor drivers.
- **Collector address is hard-coded:** the daemon always sends telemetry to `127.0.0.1:9090`, so the collector must run on the same machine. A real fleet deployment needs a configurable remote endpoint.
- **No encryption or authentication:** telemetry is plain JSON over UDP. `proto/telemetry.proto` describes the planned move to gRPC or MQTT over TLS.
- **Single unit per collector:** the collector keeps only the most recent health packet and does not tell units apart.
- **Frame-by-frame matching:** fusion pairs individual LiDAR and camera frames. A production system would add extrinsic calibration between the sensors, track objects over time, and attach a confidence score to each alert.
- **No fleet management:** there are no unit identities or remote software updates.
