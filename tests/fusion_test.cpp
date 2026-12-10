#include "fusion_engine.hpp"
#include "ring_buffer.hpp"

#include <cassert>
#include <iostream>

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

int main() {
    test_ring_buffer_backpressure();
    test_fusion_stopped_vehicle_alert();
    test_fusion_rejects_stale_timestamp();
    test_fusion_rejects_spatial_mismatch();
    std::cout << "All fusion unit tests passed!\n";
    return 0;
}
