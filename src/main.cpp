#include "fusion_engine.hpp"
#include "ring_buffer.hpp"
#include "sd_notify.hpp"
#include "sensor_types.hpp"
#include "sys_monitor.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

std::atomic<bool> g_running{true};

void handle_signal(int) {
    g_running.store(false, std::memory_order_relaxed);
}

std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// Liveness of a worker thread: the thread stamps it every loop iteration and the
// main loop withholds systemd watchdog pings if any worker stops stamping, so a
// hung pipeline gets restarted rather than kept alive by a healthy main thread.
struct Heartbeat {
    const char* name;
    std::atomic<std::int64_t> last_ms{now_ms()};

    void beat() { last_ms.store(now_ms(), std::memory_order_relaxed); }
    bool stale(std::int64_t now, std::int64_t threshold_ms) const {
        return now - last_ms.load(std::memory_order_relaxed) > threshold_ms;
    }
};

// Worker loops iterate every <=100 ms; 2 s without a beat means the thread is stuck.
constexpr std::int64_t kStallThresholdMs = 2000;

class UdpTelemetryClient {
public:
    UdpTelemetryClient(const std::string& host, std::uint16_t port) {
        sock_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        std::memset(&addr_, 0, sizeof(addr_));
        addr_.sin_family = AF_INET;
        addr_.sin_port = htons(port);
        ::inet_pton(AF_INET, host.c_str(), &addr_.sin_addr);
    }

    ~UdpTelemetryClient() {
        if (sock_ >= 0) {
            ::close(sock_);
        }
    }

    void send_json(const std::string& payload) const {
        if (sock_ < 0) {
            return;
        }
        ::sendto(sock_,
                 payload.data(),
                 payload.size(),
                 MSG_DONTWAIT,
                 reinterpret_cast<const sockaddr*>(&addr_),
                 sizeof(addr_));
    }

private:
    int sock_{-1};
    sockaddr_in addr_{};
};

}  // namespace

int main() {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    edge::RingBuffer<edge::LidarFrame> lidar_queue(32);
    edge::RingBuffer<edge::CameraFrame> camera_queue(64);
    edge::FusionEngine fusion_engine;
    UdpTelemetryClient telemetry("127.0.0.1", 9090);

    std::atomic<std::uint64_t> fused_total{0};
    Heartbeat lidar_hb{"lidar"};
    Heartbeat camera_hb{"camera"};
    Heartbeat fusion_hb{"fusion"};
    const auto start_time = std::chrono::steady_clock::now();

    std::cout << "[edge-fusion] Starting daemon (Ctrl+C to stop)...\n";

    // LiDAR Producer Thread (~10 Hz)
    std::thread lidar_thread([&]() {
        std::mt19937 rng(42);
        std::uniform_real_distribution<double> noise(-0.25, 0.25);
        std::uint64_t seq = 0;

        while (g_running.load(std::memory_order_relaxed)) {
            lidar_hb.beat();
            ++seq;
            // Simulate a vehicle slowing down and stopping every 15th frame
            const bool simulate_stop = (seq % 15 == 0);
            edge::LidarFrame frame{
                seq,
                now_ms(),
                101,
                24.0 + noise(rng),
                3.5 + noise(rng),
                simulate_stop ? 0.0 : 14.2};
            lidar_queue.push(std::move(frame));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });

    // Camera Producer Thread (~30 Hz)
    std::thread camera_thread([&]() {
        std::mt19937 rng(99);
        std::uniform_real_distribution<double> noise(-0.30, 0.30);
        std::uint64_t seq = 0;

        while (g_running.load(std::memory_order_relaxed)) {
            camera_hb.beat();
            ++seq;
            edge::CameraFrame frame{
                seq,
                now_ms(),
                101,
                24.1 + noise(rng),
                3.4 + noise(rng),
                0.93,
                "vehicle"};
            camera_queue.push(std::move(frame));
            std::this_thread::sleep_for(std::chrono::milliseconds(33));
        }
    });

    // Sensor Fusion Consumer Thread
    std::thread fusion_thread([&]() {
        std::optional<edge::CameraFrame> latest_cam;

        while (g_running.load(std::memory_order_relaxed)) {
            fusion_hb.beat();
            auto lidar_opt = lidar_queue.pop_for(std::chrono::milliseconds(50));
            if (!lidar_opt) {
                continue;
            }

            // Drain camera queue to pick the freshest frame closest to LiDAR timestamp
            while (auto cam_opt = camera_queue.try_pop()) {
                latest_cam = std::move(cam_opt);
            }

            if (!latest_cam) {
                continue;
            }

            if (auto fused = fusion_engine.fuse(*lidar_opt, *latest_cam)) {
                const auto total = fused_total.fetch_add(1, std::memory_order_relaxed) + 1;

                std::ostringstream oss;
                oss << "{\"type\":\"track\",\"object_id\":" << fused->object_id
                    << ",\"skew_ms\":" << fused->sync_skew_ms
                    << ",\"x\":" << fused->x_meters
                    << ",\"y\":" << fused->y_meters
                    << ",\"speed_mps\":" << fused->speed_mps
                    << ",\"alert\":" << (fused->stopped_vehicle_alert ? "true" : "false") << "}";
                telemetry.send_json(oss.str());

                if (fused->stopped_vehicle_alert) {
                    std::cout << "[ALERT] Stopped vehicle detected! id=" << fused->object_id
                              << " pos=(" << fused->x_meters << ", " << fused->y_meters << ")"
                              << " skew=" << fused->sync_skew_ms << "ms\n";
                } else if (total % 10 == 0) {
                    std::cout << "[FUSED] tracks=" << total
                              << " speed=" << fused->speed_mps << "m/s"
                              << " skew=" << fused->sync_skew_ms << "ms\n";
                }
            }
        }
    });

    // systemd integration: WatchdogSec= arrives as $WATCHDOG_USEC. Ping at half the
    // timeout (per sd_watchdog_enabled(3)), never slower than the 1 Hz health tick.
    const auto watchdog_timeout = edge::sd_watchdog_timeout();
    const bool watchdog_enabled = watchdog_timeout.count() > 0;
    auto tick = std::chrono::milliseconds(1000);
    if (watchdog_enabled) {
        tick = std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(watchdog_timeout / 2),
                          std::chrono::milliseconds(1), tick);
        std::cout << "[edge-fusion] systemd watchdog enabled: timeout="
                  << watchdog_timeout.count() / 1000 << "ms ping=" << tick.count() << "ms\n";
    }
    edge::sd_notify("READY=1\nSTATUS=Fusing LiDAR and camera streams");

    // Device Health & Watchdog Loop (health telemetry at 1 Hz)
    const Heartbeat* const workers[] = {&lidar_hb, &camera_hb, &fusion_hb};
    const char* reported_stall = nullptr;
    auto next_health = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (g_running.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(tick);
        if (!g_running.load(std::memory_order_relaxed)) {
            break;
        }

        if (watchdog_enabled) {
            const auto now = now_ms();
            const auto stalled = std::find_if(std::begin(workers), std::end(workers),
                                              [now](const Heartbeat* hb) {
                                                  return hb->stale(now, kStallThresholdMs);
                                              });
            if (stalled == std::end(workers)) {
                edge::sd_notify("WATCHDOG=1");
                reported_stall = nullptr;
            } else if (reported_stall != (*stalled)->name) {
                // Withhold the ping; systemd restarts the unit once WatchdogSec expires.
                reported_stall = (*stalled)->name;
                std::cerr << "[edge-fusion] " << reported_stall
                          << " thread stalled; withholding watchdog ping\n";
                edge::sd_notify(std::string("STATUS=Stalled: ") + reported_stall + " thread");
            }
        }

        if (std::chrono::steady_clock::now() < next_health) {
            continue;
        }
        next_health += std::chrono::seconds(1);

        const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::steady_clock::now() - start_time)
                                .count();
        const std::size_t rss_kb = edge::read_process_rss_kb();
        const auto total = fused_total.load(std::memory_order_relaxed);

        std::ostringstream health;
        health << "{\"type\":\"health\",\"uptime_sec\":" << uptime
               << ",\"rss_kb\":" << rss_kb
               << ",\"lidar_dropped\":" << lidar_queue.dropped_count()
               << ",\"camera_dropped\":" << camera_queue.dropped_count()
               << ",\"fused_total\":" << total << "}";
        telemetry.send_json(health.str());

        if (reported_stall == nullptr) {
            edge::sd_notify("STATUS=Fusing: tracks=" + std::to_string(total) +
                            " rss=" + std::to_string(rss_kb) + "KiB");
        }
    }

    edge::sd_notify("STOPPING=1");

    std::cout << "[edge-fusion] Shutting down gracefully...\n";
    lidar_queue.close();
    camera_queue.close();

    lidar_thread.join();
    camera_thread.join();
    fusion_thread.join();

    std::cout << "[edge-fusion] Clean exit. Total fused tracks: " << fused_total.load() << "\n";
    return 0;
}
