#include "fusion_engine.hpp"

#include <cmath>
#include <cstdlib>

namespace edge {

std::optional<FusedTrack> FusionEngine::fuse(const LidarFrame& lidar,
                                             const CameraFrame& camera) const {
    const std::int64_t skew_ms = std::llabs(lidar.timestamp_ms - camera.timestamp_ms);
    if (skew_ms > config_.max_time_skew_ms) {
        return std::nullopt;
    }

    if (camera.confidence < config_.min_camera_confidence) {
        return std::nullopt;
    }

    const double dx = lidar.x_meters - camera.x_meters;
    const double dy = lidar.y_meters - camera.y_meters;
    const double distance = std::hypot(dx, dy);
    if (distance > config_.max_spatial_distance_m) {
        return std::nullopt;
    }

    // Weight position toward higher-precision LiDAR (0.7) + Camera (0.3)
    FusedTrack track;
    track.object_id = lidar.object_id;
    track.fused_timestamp_ms = (lidar.timestamp_ms + camera.timestamp_ms) / 2;
    track.sync_skew_ms = skew_ms;
    track.x_meters = 0.7 * lidar.x_meters + 0.3 * camera.x_meters;
    track.y_meters = 0.7 * lidar.y_meters + 0.3 * camera.y_meters;
    track.speed_mps = lidar.speed_mps;
    track.confidence = camera.confidence;
    track.label = camera.label;
    track.stopped_vehicle_alert =
        (camera.label == "vehicle" && lidar.speed_mps <= config_.stopped_speed_threshold_mps);

    return track;
}

}  // namespace edge
