// ---------------------------------------------------------------------------
// argus/core/ring_buffer.hpp
//
// A fixed-capacity circular buffer that overwrites its oldest entry when full.
//
// Plain English: a dashcam. It records continuously onto a loop of fixed
// length, endlessly writing over the oldest footage. Memory usage is constant
// and known up front — it never grows, no matter how long the program runs.
//
// Argus uses this for the pre-roll buffer: the reason an alert clip can show
// you the ten seconds *before* the trigger. When something fires, we already
// have that history sitting in memory.
//
// Technical name: circular buffer / ring buffer.
// ---------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace argus {

/// Single-threaded circular buffer. Use RingBufferMT when threads share it.
template <typename T>
class RingBuffer {
public:
    explicit RingBuffer(std::size_t capacity)
        : capacity_{capacity == 0 ? 1 : capacity} {
        storage_.resize(capacity_);
    }

    /// Append an item, evicting the oldest if the buffer is full.
    void push(T item) {
        storage_[head_] = std::move(item);
        head_           = (head_ + 1) % capacity_;

        if (size_ < capacity_) {
            ++size_;
        } else {
            // We just overwrote the oldest entry, so the tail advances too.
            tail_ = (tail_ + 1) % capacity_;
            ++evicted_;
        }
    }

    /// All buffered items, oldest first. Copies — callers use this to snapshot
    /// the history at the moment an event fires.
    [[nodiscard]] std::vector<T> snapshot() const {
        std::vector<T> out;
        out.reserve(size_);
        for (std::size_t i = 0; i < size_; ++i) {
            out.push_back(storage_[(tail_ + i) % capacity_]);
        }
        return out;
    }

    /// The i-th oldest item (0 == oldest).
    [[nodiscard]] const T& at(std::size_t i) const {
        return storage_[(tail_ + i) % capacity_];
    }

    [[nodiscard]] std::optional<T> newest() const {
        if (size_ == 0) {
            return std::nullopt;
        }
        return storage_[(head_ + capacity_ - 1) % capacity_];
    }

    [[nodiscard]] std::optional<T> oldest() const {
        if (size_ == 0) {
            return std::nullopt;
        }
        return storage_[tail_];
    }

    void clear() {
        head_ = 0;
        tail_ = 0;
        size_ = 0;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] bool full() const noexcept { return size_ == capacity_; }

    /// How many items have been overwritten over the buffer's lifetime.
    [[nodiscard]] std::size_t evicted() const noexcept { return evicted_; }

private:
    std::vector<T> storage_;
    std::size_t    capacity_;
    std::size_t    head_{0};     ///< next write position
    std::size_t    tail_{0};     ///< oldest valid item
    std::size_t    size_{0};
    std::size_t    evicted_{0};
};

/// Thread-safe wrapper. The decode thread writes while the alert thread reads a
/// snapshot, so the pre-roll buffer needs this.
template <typename T>
class RingBufferMT {
public:
    explicit RingBufferMT(std::size_t capacity) : buf_{capacity} {}

    void push(T item) {
        const std::lock_guard lock{mutex_};
        buf_.push(std::move(item));
    }

    [[nodiscard]] std::vector<T> snapshot() const {
        const std::lock_guard lock{mutex_};
        return buf_.snapshot();
    }

    /// Snapshot, then drop everything before the last element for which
    /// `is_boundary` is true.
    ///
    /// This exists for one specific reason: compressed video can only be
    /// decoded starting from a keyframe. If we hand a player a clip that begins
    /// mid-sequence, it renders grey mush. So before exporting we rewind to the
    /// most recent keyframe. Returns an empty vector if no boundary exists —
    /// better to skip the clip than to emit an unplayable file.
    template <typename Predicate>
    [[nodiscard]] std::vector<T> snapshot_from_last_boundary(Predicate is_boundary) const {
        std::vector<T> all = snapshot();

        std::size_t start = all.size();
        for (std::size_t i = all.size(); i-- > 0;) {
            if (is_boundary(all[i])) {
                start = i;
                break;
            }
        }

        if (start >= all.size()) {
            return {};
        }
        return std::vector<T>(all.begin() + static_cast<std::ptrdiff_t>(start),
                              all.end());
    }

    void clear() {
        const std::lock_guard lock{mutex_};
        buf_.clear();
    }

    [[nodiscard]] std::size_t size() const {
        const std::lock_guard lock{mutex_};
        return buf_.size();
    }

    [[nodiscard]] std::size_t capacity() const {
        const std::lock_guard lock{mutex_};
        return buf_.capacity();
    }

private:
    mutable std::mutex mutex_;
    RingBuffer<T>      buf_;
};

}  // namespace argus
