#include "fusion_engine.hpp"
#include "ring_buffer.hpp"
#include "sd_notify.hpp"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stddef.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

void test_ring_buffer_backpressure() {
    edge::RingBuffer<int> rb(2);
    rb.push(10);
    rb.push(20);
    rb.push(30);  // Evicts 10

    assert(rb.size() == 2);
    assert(rb.dropped_count() == 1);

    auto first = rb.try_pop();
    assert(first.has_value() && *first == 20);
    auto second = rb.try_pop();
    assert(second.has_value() && *second == 30);
}

void test_fusion_stopped_vehicle_alert() {
    edge::FusionEngine engine;
    edge::LidarFrame lidar{1, 1000, 7, 15.0, 2.0, 0.0};
    edge::CameraFrame cam{2, 1012, 7, 15.2, 2.1, 0.95, "vehicle"};

    auto result = engine.fuse(lidar, cam);
    assert(result.has_value());
    assert(result->sync_skew_ms == 12);
    assert(result->stopped_vehicle_alert == true);
}

void test_fusion_rejects_stale_timestamp() {
    edge::FusionEngine engine;
    edge::LidarFrame lidar{1, 1000, 7, 15.0, 2.0, 10.0};
    edge::CameraFrame cam{2, 1080, 7, 15.0, 2.0, 0.95, "vehicle"};  // 80ms skew > 25ms

    auto result = engine.fuse(lidar, cam);
    assert(!result.has_value());
}

void test_fusion_rejects_spatial_mismatch() {
    edge::FusionEngine engine;
    edge::LidarFrame lidar{1, 1000, 7, 15.0, 2.0, 10.0};
    edge::CameraFrame cam{2, 1005, 7, 30.0, 10.0, 0.95, "vehicle"};  // > 2.0m apart

    auto result = engine.fuse(lidar, cam);
    assert(!result.has_value());
}


// Binds an AF_UNIX datagram socket at `name` ('@' = abstract), points
// $NOTIFY_SOCKET at it, sends `state` via edge::sd_notify and returns what arrived.
std::string roundtrip_notify(const std::string& name, const std::string& state) {
    const int fd = ::socket(AF_UNIX, SOCK_DGRAM, 0);
    assert(fd >= 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, name.data(), name.size());
    if (name[0] == '@') {
        addr.sun_path[0] = '\0';
    } else {
        ::unlink(name.c_str());
    }
    const auto len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + name.size());
    const int bound = ::bind(fd, reinterpret_cast<const sockaddr*>(&addr), len);
    assert(bound == 0);

    ::setenv("NOTIFY_SOCKET", name.c_str(), 1);
    const bool sent = edge::sd_notify(state);
    assert(sent);

    char buf[256] = {};
    const ssize_t n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
    ::close(fd);
    if (name[0] != '@') {
        ::unlink(name.c_str());
    }
    ::unsetenv("NOTIFY_SOCKET");
    assert(n > 0);
    return std::string(buf, static_cast<std::size_t>(n));
}

void test_sd_notify_protocol() {
    ::unsetenv("NOTIFY_SOCKET");
    assert(!edge::sd_notify("READY=1"));  // not under systemd -> no-op

    const std::string path = "/tmp/fusion_test_notify." + std::to_string(::getpid());
    assert(roundtrip_notify(path, "READY=1\nSTATUS=ok") == "READY=1\nSTATUS=ok");

    const std::string abstract_name = "@fusion_test_notify." + std::to_string(::getpid());
    assert(roundtrip_notify(abstract_name, "WATCHDOG=1") == "WATCHDOG=1");
}

void test_sd_watchdog_timeout() {
    ::unsetenv("WATCHDOG_USEC");
    ::unsetenv("WATCHDOG_PID");
    assert(edge::sd_watchdog_timeout().count() == 0);

    ::setenv("WATCHDOG_USEC", "10000000", 1);
    assert(edge::sd_watchdog_timeout() == std::chrono::seconds(10));

    ::setenv("WATCHDOG_PID", std::to_string(::getpid()).c_str(), 1);
    assert(edge::sd_watchdog_timeout() == std::chrono::seconds(10));

    ::setenv("WATCHDOG_PID", std::to_string(::getpid() + 1).c_str(), 1);  // meant for another process
    assert(edge::sd_watchdog_timeout().count() == 0);

    ::unsetenv("WATCHDOG_PID");
    ::setenv("WATCHDOG_USEC", "garbage", 1);
    assert(edge::sd_watchdog_timeout().count() == 0);
    ::unsetenv("WATCHDOG_USEC");
}

int main() {
    test_ring_buffer_backpressure();
    test_fusion_stopped_vehicle_alert();
    test_fusion_rejects_stale_timestamp();
    test_fusion_rejects_spatial_mismatch();
    test_sd_notify_protocol();
    test_sd_watchdog_timeout();
    std::cout << "All unit tests passed!\n";
    return 0;
}
