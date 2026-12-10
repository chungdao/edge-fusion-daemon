#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>

namespace edge {

/**
 * Thread-safe bounded ring buffer designed for deterministic memory usage
 * on Linux edge devices. When full, evicts the oldest item so real-time
 * sensor producer threads never stall indefinitely.
 */
template <typename T>
class RingBuffer {
public:
    explicit RingBuffer(std::size_t capacity)
        : capacity_(capacity > 0 ? capacity : 1) {}

    void push(T item) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (buffer_.size() >= capacity_) {
                buffer_.pop_front();
                dropped_count_.fetch_add(1, std::memory_order_relaxed);
            }
            buffer_.push_back(std::move(item));
        }
        cv_.notify_one();
    }

    std::optional<T> pop_for(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cv_.wait_for(lock, timeout, [this] { return !buffer_.empty() || closed_; })) {
            return std::nullopt;
        }
        if (buffer_.empty()) {
            return std::nullopt;
        }
        T item = std::move(buffer_.front());
        buffer_.pop_front();
        return item;
    }

    std::optional<T> try_pop() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (buffer_.empty()) {
            return std::nullopt;
        }
        T item = std::move(buffer_.front());
        buffer_.pop_front();
        return item;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return buffer_.size();
    }

    std::size_t capacity() const noexcept { return capacity_; }

    std::uint64_t dropped_count() const noexcept {
        return dropped_count_.load(std::memory_order_relaxed);
    }

private:
    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<T> buffer_;
    bool closed_{false};
    std::atomic<std::uint64_t> dropped_count_{0};
};

}  // namespace edge
