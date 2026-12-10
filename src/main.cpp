#include "fusion_engine.hpp"
#include "ring_buffer.hpp"
#include "sensor_types.hpp"
#include "sys_monitor.hpp"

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
    const auto start_time = std::chrono::steady_clock::now();

    std::cout << "[edge-fusion] Starting daemon (Ctrl+C to stop)...\n";

    // LiDAR Producer Thread (~10 Hz)
    std::thread lidar_thread([&]() {
        std::mt19937 rng(42);
        std::uniform_real_distribution<double> noise(-0.25, 0.25);
        std::uint64_t seq = 0;

        while (g_running.load(std::memory_order_relaxed)) {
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

    // Device Health & Watchdog Telemetry Loop (1 Hz)
    while (g_running.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!g_running.load(std::memory_order_relaxed)) {
            break;
        }
        const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::steady_clock::now() - start_time)
                                .count();
        const std::size_t rss_kb = edge::read_process_rss_kb();

        std::ostringstream health;
        health << "{\"type\":\"health\",\"uptime_sec\":" << uptime
               << ",\"rss_kb\":" << rss_kb
               << ",\"lidar_dropped\":" << lidar_queue.dropped_count()
               << ",\"camera_dropped\":" << camera_queue.dropped_count()
               << ",\"fused_total\":" << fused_total.load(std::memory_order_relaxed) << "}";
        telemetry.send_json(health.str());
    }

    std::cout << "[edge-fusion] Shutting down gracefully...\n";
    lidar_queue.close();
    camera_queue.close();

    lidar_thread.join();
    camera_thread.join();
    fusion_thread.join();

    std::cout << "[edge-fusion] Clean exit. Total fused tracks: " << fused_total.load() << "\n";
    return 0;
}
