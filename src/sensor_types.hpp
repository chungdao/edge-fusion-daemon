#pragma once

#include <cstdint>
#include <string>

namespace edge {

struct LidarFrame {
    std::uint64_t sequence_id{0};
    std::int64_t timestamp_ms{0};
    int object_id{0};
    double x_meters{0.0};
    double y_meters{0.0};
    double speed_mps{0.0};
};

struct CameraFrame {
    std::uint64_t sequence_id{0};
    std::int64_t timestamp_ms{0};
    int object_id{0};
    double x_meters{0.0};
    double y_meters{0.0};
    double confidence{0.0};
    std::string label{"vehicle"};
};

struct FusedTrack {
    int object_id{0};
    std::int64_t fused_timestamp_ms{0};
    std::int64_t sync_skew_ms{0};
    double x_meters{0.0};
    double y_meters{0.0};
    double speed_mps{0.0};
    double confidence{0.0};
    std::string label;
    bool stopped_vehicle_alert{false};
};

struct DeviceHealth {
    std::int64_t timestamp_ms{0};
    std::uint64_t uptime_sec{0};
    std::size_t rss_memory_kb{0};
    std::uint64_t lidar_dropped{0};
    std::uint64_t camera_dropped{0};
    std::uint64_t fused_total{0};
};

}  // namespace edge
