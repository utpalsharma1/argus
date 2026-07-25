#include "argus/core/metrics.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>

namespace argus::metrics {
namespace {

/// Atomically apply `op` to a double. std::atomic<double>::fetch_add exists in
/// C++20 but is not universally optimised, and there is no fetch_min/fetch_max
/// at all, so a compare-exchange loop is the portable way to do all three.
template <typename Op>
void atomic_update(std::atomic<double>& target, double operand, Op op) noexcept {
    double cur = target.load(std::memory_order_relaxed);
    double next = op(cur, operand);
    while (next != cur &&
           !target.compare_exchange_weak(cur, next,
                                         std::memory_order_relaxed,
                                         std::memory_order_relaxed)) {
        next = op(cur, operand);
    }
}

std::string fmt(double v, int precision = 2) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(precision) << v;
    return oss.str();
}

}  // namespace

// ---------------------------------------------------------------------------
// LatencyHistogram
// ---------------------------------------------------------------------------
LatencyHistogram::LatencyHistogram() {
    for (auto& b : buckets_) {
        b.store(0, std::memory_order_relaxed);
    }
    min_.store(std::numeric_limits<double>::infinity(), std::memory_order_relaxed);
    max_.store(0.0, std::memory_order_relaxed);
}

void LatencyHistogram::observe(double ms) noexcept {
    if (!std::isfinite(ms) || ms < 0.0) {
        return;  // a clock glitch must not corrupt the statistics
    }

    // Linear scan over 19 bounds. A binary search would be asymptotically
    // better and measurably slower — the array is one cache line's worth of
    // doubles and the branch predictor handles it well.
    std::size_t idx = kBounds.size();  // overflow bucket
    for (std::size_t i = 0; i < kBounds.size(); ++i) {
        if (ms <= kBounds[i]) {
            idx = i;
            break;
        }
    }

    buckets_[idx].fetch_add(1, std::memory_order_relaxed);
    count_.fetch_add(1, std::memory_order_relaxed);

    atomic_update(sum_, ms, [](double a, double b) { return a + b; });
    atomic_update(min_, ms, [](double a, double b) { return std::min(a, b); });
    atomic_update(max_, ms, [](double a, double b) { return std::max(a, b); });
}

double LatencyHistogram::percentile(std::uint64_t total, double q) const noexcept {
    if (total == 0) {
        return 0.0;
    }

    const auto target = static_cast<std::uint64_t>(
        std::ceil(q * static_cast<double>(total)));

    std::uint64_t cumulative = 0;
    for (std::size_t i = 0; i < kNumBuckets; ++i) {
        const std::uint64_t n = buckets_[i].load(std::memory_order_relaxed);
        const std::uint64_t before = cumulative;
        cumulative += n;

        if (cumulative >= target && n > 0) {
            const double lo = (i == 0) ? 0.0 : kBounds[i - 1];
            const double hi = (i < kBounds.size())
                                  ? kBounds[i]
                                  : max_.load(std::memory_order_relaxed);

            // Assume samples are spread uniformly inside the bucket and
            // interpolate. Error is bounded by the bucket width.
            const double into = static_cast<double>(target - before);
            const double frac = into / static_cast<double>(n);
            return lo + (hi - lo) * frac;
        }
    }

    return max_.load(std::memory_order_relaxed);
}

LatencyHistogram::Snapshot LatencyHistogram::snapshot() const noexcept {
    Snapshot s;
    s.count  = count_.load(std::memory_order_relaxed);
    s.sum_ms = sum_.load(std::memory_order_relaxed);
    s.max_ms = max_.load(std::memory_order_relaxed);

    const double mn = min_.load(std::memory_order_relaxed);
    s.min_ms = std::isfinite(mn) ? mn : 0.0;

    if (s.count > 0) {
        s.mean_ms = s.sum_ms / static_cast<double>(s.count);
        s.p50 = percentile(s.count, 0.50);
        s.p90 = percentile(s.count, 0.90);
        s.p99 = percentile(s.count, 0.99);
    }
    return s;
}

void LatencyHistogram::reset() noexcept {
    for (auto& b : buckets_) {
        b.store(0, std::memory_order_relaxed);
    }
    count_.store(0, std::memory_order_relaxed);
    sum_.store(0.0, std::memory_order_relaxed);
    min_.store(std::numeric_limits<double>::infinity(), std::memory_order_relaxed);
    max_.store(0.0, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------
Registry& Registry::instance() {
    // Function-local static: thread-safe initialisation guaranteed by the
    // standard since C++11, and it sidesteps the static initialisation order
    // fiasco because construction happens on first use rather than at startup.
    static Registry reg;
    return reg;
}

Counter& Registry::counter(const std::string& name) {
    const std::lock_guard lock{mutex_};
    auto it = counters_.find(name);
    if (it == counters_.end()) {
        it = counters_.emplace(name, std::make_unique<Counter>()).first;
    }
    return *it->second;
}

Gauge& Registry::gauge(const std::string& name) {
    const std::lock_guard lock{mutex_};
    auto it = gauges_.find(name);
    if (it == gauges_.end()) {
        it = gauges_.emplace(name, std::make_unique<Gauge>()).first;
    }
    return *it->second;
}

LatencyHistogram& Registry::histogram(const std::string& name) {
    const std::lock_guard lock{mutex_};
    auto it = histograms_.find(name);
    if (it == histograms_.end()) {
        it = histograms_.emplace(name, std::make_unique<LatencyHistogram>()).first;
    }
    return *it->second;
}

std::string Registry::render_text() const {
    const std::lock_guard lock{mutex_};
    std::ostringstream out;

    out << "\n";
    out << "  LATENCY (milliseconds)\n";
    out << "  " << std::string(78, '-') << "\n";
    out << "  " << std::left << std::setw(30) << "stage"
        << std::right << std::setw(9)  << "count"
        << std::setw(9) << "mean"
        << std::setw(9) << "p50"
        << std::setw(9) << "p90"
        << std::setw(9) << "p99"
        << std::setw(9) << "max" << "\n";

    for (const auto& [name, hist] : histograms_) {
        const auto s = hist->snapshot();
        if (s.count == 0) {
            continue;
        }
        out << "  " << std::left << std::setw(30) << name
            << std::right << std::setw(9) << s.count
            << std::setw(9) << fmt(s.mean_ms)
            << std::setw(9) << fmt(s.p50)
            << std::setw(9) << fmt(s.p90)
            << std::setw(9) << fmt(s.p99)
            << std::setw(9) << fmt(s.max_ms) << "\n";
    }

    out << "\n  COUNTERS\n";
    out << "  " << std::string(78, '-') << "\n";
    for (const auto& [name, c] : counters_) {
        out << "  " << std::left << std::setw(40) << name
            << std::right << std::setw(14) << c->value() << "\n";
    }

    out << "\n  GAUGES\n";
    out << "  " << std::string(78, '-') << "\n";
    for (const auto& [name, g] : gauges_) {
        out << "  " << std::left << std::setw(40) << name
            << std::right << std::setw(14) << fmt(g->value()) << "\n";
    }
    out << "\n";

    return out.str();
}

std::string Registry::render_prometheus() const {
    const std::lock_guard lock{mutex_};
    std::ostringstream out;

    auto sanitise = [](const std::string& s) {
        std::string r = s;
        std::replace(r.begin(), r.end(), '.', '_');
        std::replace(r.begin(), r.end(), '-', '_');
        return "argus_" + r;
    };

    for (const auto& [name, c] : counters_) {
        const std::string m = sanitise(name);
        out << "# TYPE " << m << " counter\n" << m << ' ' << c->value() << '\n';
    }

    for (const auto& [name, g] : gauges_) {
        const std::string m = sanitise(name);
        out << "# TYPE " << m << " gauge\n" << m << ' ' << g->value() << '\n';
    }

    for (const auto& [name, hist] : histograms_) {
        const auto s = hist->snapshot();
        const std::string m = sanitise(name) + "_ms";
        out << "# TYPE " << m << " summary\n";
        out << m << "{quantile=\"0.5\"} "  << s.p50 << '\n';
        out << m << "{quantile=\"0.9\"} "  << s.p90 << '\n';
        out << m << "{quantile=\"0.99\"} " << s.p99 << '\n';
        out << m << "_sum "   << s.sum_ms << '\n';
        out << m << "_count " << s.count  << '\n';
    }

    return out.str();
}

std::string Registry::render_json() const {
    const std::lock_guard lock{mutex_};
    std::ostringstream out;
    out << "{\n";

    out << "  \"histograms\": {\n";
    bool first = true;
    for (const auto& [name, hist] : histograms_) {
        const auto s = hist->snapshot();
        if (!first) {
            out << ",\n";
        }
        first = false;
        out << "    \"" << name << "\": {"
            << "\"count\": "  << s.count
            << ", \"mean\": " << s.mean_ms
            << ", \"p50\": "  << s.p50
            << ", \"p90\": "  << s.p90
            << ", \"p99\": "  << s.p99
            << ", \"min\": "  << s.min_ms
            << ", \"max\": "  << s.max_ms << "}";
    }
    out << "\n  },\n";

    out << "  \"counters\": {\n";
    first = true;
    for (const auto& [name, c] : counters_) {
        if (!first) {
            out << ",\n";
        }
        first = false;
        out << "    \"" << name << "\": " << c->value();
    }
    out << "\n  },\n";

    out << "  \"gauges\": {\n";
    first = true;
    for (const auto& [name, g] : gauges_) {
        if (!first) {
            out << ",\n";
        }
        first = false;
        out << "    \"" << name << "\": " << g->value();
    }
    out << "\n  }\n}\n";

    return out.str();
}

void Registry::reset_all() {
    const std::lock_guard lock{mutex_};
    for (auto& [_, c] : counters_) {
        c->reset();
    }
    for (auto& [_, h] : histograms_) {
        h->reset();
    }
}

}  // namespace argus::metrics
