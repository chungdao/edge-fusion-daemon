#pragma once

#include "sensor_types.hpp"

#include <cstdint>
#include <optional>

namespace edge {

struct FusionConfig {
    std::int64_t max_time_skew_ms{25};
    double max_spatial_distance_m{2.0};
    double stopped_speed_threshold_mps{0.3};
    double min_camera_confidence{0.60};
};

class FusionEngine {
public:
    explicit FusionEngine(FusionConfig config = FusionConfig{})
        : config_(config) {}

    std::optional<FusedTrack> fuse(const LidarFrame& lidar, const CameraFrame& camera) const;

private:
    FusionConfig config_;
};

}  // namespace edge
