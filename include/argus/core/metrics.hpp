// ---------------------------------------------------------------------------
// argus/core/metrics.hpp
//
// Measurement infrastructure. Counters, gauges and latency histograms.
//
// Plain English: you cannot optimise what you do not measure, and you cannot
// claim a performance number you did not measure. This file is what turns
// "it feels fast" into "p99 decode latency is 11.4 ms across 8 streams".
//
// Every stage of the pipeline is timed separately, so when the system is too
// slow we know *which* stage to fix rather than guessing. That distinction —
// measuring per stage instead of end-to-end only — is what makes optimisation
// an engineering activity instead of a superstition.
//
// Why percentiles and not averages: an average hides the failures. If 99 frames
// take 10 ms and one takes 2 seconds, the average is a comfortable 30 ms while
// a person actually waited two seconds for their alert. p99 tells the truth.
// ---------------------------------------------------------------------------
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "argus/core/types.hpp"

namespace argus::metrics {

// ---------------------------------------------------------------------------
// Counter — a value that only ever goes up (frames decoded, alerts sent).
// ---------------------------------------------------------------------------
class Counter {
public:
    void inc(std::uint64_t n = 1) noexcept {
        value_.fetch_add(n, std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t value() const noexcept {
        return value_.load(std::memory_order_relaxed);
    }
    void reset() noexcept { value_.store(0, std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> value_{0};
};

// ---------------------------------------------------------------------------
// Gauge — a value that goes up and down (queue depth, active tracks).
// ---------------------------------------------------------------------------
class Gauge {
public:
    void set(double v) noexcept { value_.store(v, std::memory_order_relaxed); }
    void add(double d) noexcept {
        double cur = value_.load(std::memory_order_relaxed);
        while (!value_.compare_exchange_weak(cur, cur + d,
                                             std::memory_order_relaxed)) {
            // retry with refreshed `cur`
        }
    }
    [[nodiscard]] double value() const noexcept {
        return value_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<double> value_{0.0};
};

// ---------------------------------------------------------------------------
// LatencyHistogram
//
// Records how long something took, bucketed. Bucketing rather than storing
// every sample means constant memory and lock-free updates, at the cost of
// percentiles being interpolated rather than exact — the same trade-off
// Prometheus makes, and the accuracy is far better than we need.
// ---------------------------------------------------------------------------
class LatencyHistogram {
public:
    /// Upper bounds in milliseconds. Chosen to be dense where our stages
    /// actually live (1–100 ms) and sparse in the tail.
    static constexpr std::array<double, 19> kBounds{
        0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 3.0, 5.0, 8.0,
        12.0, 20.0, 30.0, 50.0, 80.0, 120.0, 200.0, 350.0, 600.0, 1000.0};

    static constexpr std::size_t kNumBuckets = kBounds.size() + 1;  // +1 overflow

    LatencyHistogram();

    void observe(double ms) noexcept;

    struct Snapshot {
        std::uint64_t count{0};
        double sum_ms{0.0};
        double min_ms{0.0};
        double max_ms{0.0};
        double mean_ms{0.0};
        double p50{0.0};
        double p90{0.0};
        double p99{0.0};
    };

    [[nodiscard]] Snapshot snapshot() const noexcept;
    void reset() noexcept;

private:
    [[nodiscard]] double percentile(std::uint64_t total, double q) const noexcept;

    std::array<std::atomic<std::uint64_t>, kNumBuckets> buckets_;
    std::atomic<std::uint64_t> count_{0};
    std::atomic<double>        sum_{0.0};
    std::atomic<double>        min_{0.0};
    std::atomic<double>        max_{0.0};
};

// ---------------------------------------------------------------------------
// ScopedTimer — RAII stopwatch.
//
//     {
//         ScopedTimer t{hist};
//         do_expensive_thing();
//     }   // <- duration recorded here, even if do_expensive_thing() throws
//
// Using a destructor rather than an explicit stop() call means the measurement
// cannot be forgotten or skipped by an early return.
// ---------------------------------------------------------------------------
class ScopedTimer {
public:
    explicit ScopedTimer(LatencyHistogram& hist) noexcept
        : hist_{&hist}, start_{Clock::now()} {}

    ScopedTimer(const ScopedTimer&)            = delete;
    ScopedTimer& operator=(const ScopedTimer&) = delete;
    ScopedTimer(ScopedTimer&&)                 = delete;
    ScopedTimer& operator=(ScopedTimer&&)      = delete;

    ~ScopedTimer() { hist_->observe(ms_since(start_)); }

    /// Elapsed so far, without ending the measurement.
    [[nodiscard]] double elapsed_ms() const noexcept { return ms_since(start_); }

private:
    LatencyHistogram* hist_;
    TimePoint         start_;
};

// ---------------------------------------------------------------------------
// Registry — the global home for every metric, keyed by name.
// ---------------------------------------------------------------------------
class Registry {
public:
    static Registry& instance();

    Counter&          counter(const std::string& name);
    Gauge&            gauge(const std::string& name);
    LatencyHistogram& histogram(const std::string& name);

    /// Human-readable dump, for the console and for --dump-metrics.
    [[nodiscard]] std::string render_text() const;

    /// Prometheus exposition format, served on the HTTP metrics endpoint.
    [[nodiscard]] std::string render_prometheus() const;

    /// Machine-readable, for the benchmark harness and regression tracking.
    [[nodiscard]] std::string render_json() const;

    void reset_all();

private:
    Registry() = default;

    mutable std::mutex mutex_;
    std::map<std::string, std::unique_ptr<Counter>>          counters_;
    std::map<std::string, std::unique_ptr<Gauge>>            gauges_;
    std::map<std::string, std::unique_ptr<LatencyHistogram>> histograms_;
};

/// Shorthand accessors.
inline Counter&          counter(const std::string& n)   { return Registry::instance().counter(n); }
inline Gauge&            gauge(const std::string& n)     { return Registry::instance().gauge(n); }
inline LatencyHistogram& histogram(const std::string& n) { return Registry::instance().histogram(n); }

}  // namespace argus::metrics

// Two-step concatenation: the indirection is required so that __LINE__ is
// expanded to its value before being pasted, rather than pasted literally.
#define ARGUS_CONCAT_IMPL(a, b) a##b
#define ARGUS_CONCAT(a, b) ARGUS_CONCAT_IMPL(a, b)

/// Time the enclosing scope into a named histogram.
///     ARGUS_SCOPED_TIMER("vision.detect");
#define ARGUS_SCOPED_TIMER(name)                                               \
    ::argus::metrics::ScopedTimer ARGUS_CONCAT(_argus_timer_, __LINE__) {      \
        ::argus::metrics::histogram(name)                                      \
    }
