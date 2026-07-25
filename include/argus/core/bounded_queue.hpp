// ---------------------------------------------------------------------------
// argus/core/bounded_queue.hpp
//
// A fixed-capacity, thread-safe queue with an explicit overflow policy.
//
// THIS IS THE MOST IMPORTANT FILE IN THE PROJECT and the thing that separates
// Argus from a naive detection script.
//
// Plain English: cameras produce frames at a fixed rate whether or not we can
// keep up. If the AI is slower than the camera, the backlog grows. A naive
// program uses an unbounded queue, so the backlog grows forever: memory climbs,
// and — much worse — the frames being analysed get older and older. After ten
// minutes you are faithfully analysing footage from five minutes ago. A
// security system that alerts five minutes late is worse than useless, because
// it looks like it works.
//
// The fix is to make the queue a fixed size and decide, in advance, what to
// throw away when it is full. Argus defaults to DropOldest: under overload we
// discard the stalest frame and keep the freshest. We would rather analyse 6 of
// every 10 frames in real time than all 10 frames increasingly late.
//
// Technical name: bounded queue with a backpressure policy.
//
// Threading note: this uses a mutex, not a lock-free structure. That is a
// deliberate, measured choice — at Argus's rate (~100 pushes/second/stream) an
// uncontended mutex costs ~20ns and the queue is nowhere near a bottleneck.
// Lock-free queues are hard to get right and impossible to debug; we would only
// adopt one if a profile showed real contention here. See
// docs/decisions/0006-mutex-over-lockfree.md
// ---------------------------------------------------------------------------
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

namespace argus {

/// What to do when push() is called on a full queue.
enum class OverflowPolicy {
    /// Wait until a consumer makes room. Correct when no data may be lost
    /// (e.g. the alert queue — never silently drop an alarm).
    Block,

    /// Discard the oldest queued item to make room for the new one.
    /// Correct for live video: freshness beats completeness.
    DropOldest,

    /// Discard the incoming item, keep what is queued.
    /// Correct when earlier items are more valuable than later ones.
    DropNewest,
};

template <typename T>
class BoundedQueue {
public:
    explicit BoundedQueue(std::size_t capacity,
                          OverflowPolicy policy = OverflowPolicy::DropOldest)
        : capacity_{capacity == 0 ? 1 : capacity}, policy_{policy} {}

    BoundedQueue(const BoundedQueue&)            = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;
    BoundedQueue(BoundedQueue&&)                 = delete;
    BoundedQueue& operator=(BoundedQueue&&)      = delete;
    ~BoundedQueue()                              = default;

    /// Enqueue an item.
    /// @return true if the item was accepted, false if it was dropped or the
    ///         queue has been closed.
    bool push(T item) {
        {
            std::unique_lock lock{mutex_};

            if (closed_) {
                return false;
            }

            if (items_.size() >= capacity_) {
                switch (policy_) {
                    case OverflowPolicy::Block:
                        not_full_.wait(lock, [this] {
                            return closed_ || items_.size() < capacity_;
                        });
                        if (closed_) {
                            return false;
                        }
                        break;

                    case OverflowPolicy::DropOldest:
                        items_.pop_front();
                        dropped_.fetch_add(1, std::memory_order_relaxed);
                        break;

                    case OverflowPolicy::DropNewest:
                        dropped_.fetch_add(1, std::memory_order_relaxed);
                        return false;
                }
            }

            items_.push_back(std::move(item));
            const std::size_t depth = items_.size();

            // Track the high-water mark: how close we ever came to overflowing.
            // A peak that never approaches capacity means we are over-buffering
            // and adding latency for nothing.
            std::size_t prev = peak_depth_.load(std::memory_order_relaxed);
            while (depth > prev &&
                   !peak_depth_.compare_exchange_weak(prev, depth,
                                                      std::memory_order_relaxed)) {
                // retry with the updated `prev`
            }
        }
        not_empty_.notify_one();
        return true;
    }

    /// Remove and return the oldest item, blocking until one exists.
    /// @return nullopt once the queue is closed and drained.
    std::optional<T> pop() {
        std::unique_lock lock{mutex_};
        not_empty_.wait(lock, [this] { return closed_ || !items_.empty(); });

        if (items_.empty()) {
            return std::nullopt;  // closed and drained
        }

        T item = std::move(items_.front());
        items_.pop_front();
        lock.unlock();
        not_full_.notify_one();
        return item;
    }

    /// pop() with a deadline. Returns nullopt on timeout or on close.
    std::optional<T> pop_for(std::chrono::milliseconds timeout) {
        std::unique_lock lock{mutex_};
        if (!not_empty_.wait_for(lock, timeout,
                                 [this] { return closed_ || !items_.empty(); })) {
            return std::nullopt;  // timed out
        }
        if (items_.empty()) {
            return std::nullopt;
        }

        T item = std::move(items_.front());
        items_.pop_front();
        lock.unlock();
        not_full_.notify_one();
        return item;
    }

    /// Take an item only if one is immediately available. Never blocks.
    std::optional<T> try_pop() {
        std::unique_lock lock{mutex_};
        if (items_.empty()) {
            return std::nullopt;
        }
        T item = std::move(items_.front());
        items_.pop_front();
        lock.unlock();
        not_full_.notify_one();
        return item;
    }

    /// Discard everything queued. Used when a stream reconnects: the frames
    /// buffered from before the disconnect are stale by definition.
    std::size_t drain() {
        std::size_t n = 0;
        {
            const std::lock_guard lock{mutex_};
            n = items_.size();
            items_.clear();
        }
        not_full_.notify_all();
        return n;
    }

    /// Wake every blocked thread and refuse further pushes. Consumers still
    /// drain what remains, then see nullopt. This is how we shut down cleanly
    /// instead of killing threads mid-work.
    void close() {
        {
            const std::lock_guard lock{mutex_};
            closed_ = true;
        }
        not_empty_.notify_all();
        not_full_.notify_all();
    }

    [[nodiscard]] bool closed() const {
        const std::lock_guard lock{mutex_};
        return closed_;
    }

    [[nodiscard]] std::size_t size() const {
        const std::lock_guard lock{mutex_};
        return items_.size();
    }

    [[nodiscard]] bool empty() const { return size() == 0; }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    /// Total items discarded because the queue was full. Exposed as a metric;
    /// a rising drop count is the primary signal that the machine is overloaded.
    [[nodiscard]] std::uint64_t dropped() const noexcept {
        return dropped_.load(std::memory_order_relaxed);
    }

    /// Deepest the queue has ever been.
    [[nodiscard]] std::size_t peak_depth() const noexcept {
        return peak_depth_.load(std::memory_order_relaxed);
    }

private:
    mutable std::mutex      mutex_;
    std::condition_variable not_empty_;
    std::condition_variable not_full_;

    std::deque<T>  items_;
    std::size_t    capacity_;
    OverflowPolicy policy_;
    bool           closed_{false};

    std::atomic<std::uint64_t> dropped_{0};
    std::atomic<std::size_t>   peak_depth_{0};
};

}  // namespace argus
