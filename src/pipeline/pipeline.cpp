#include "argus/pipeline/pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>

#if defined(ARGUS_WITH_VIEWER)
#  include <opencv2/highgui.hpp>
#endif

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

namespace argus::pipeline {
namespace {
constexpr const char* kMod = "pipeline";
}

// ---------------------------------------------------------------------------
// InferencePool
// ---------------------------------------------------------------------------
InferencePool::InferencePool(const DetectorConfig& det_cfg,
                             const PoseConfig& pose_cfg, int num_engines,
                             int threads_per_engine)
    : available_{static_cast<std::size_t>(std::max(1, num_engines)),
                 OverflowPolicy::Block} {
    const int n = std::max(1, num_engines);

    for (int i = 0; i < n; ++i) {
        auto engine = std::make_unique<Engine>();

        engine->detector =
            std::make_unique<vision::Detector>(det_cfg, threads_per_engine);

        if (pose_cfg.enabled) {
            try {
                engine->pose = std::make_unique<vision::PoseEstimator>(
                    pose_cfg, threads_per_engine);
                pose_enabled_ = true;
            } catch (const std::exception& e) {
                // Pose is an enhancement, not a requirement. A missing pose
                // model degrades the fall and struggle rules but must not stop
                // the system from running at all.
                LOG_WARN(kMod, "pose model unavailable (" << e.what()
                                                          << ") — continuing "
                                                             "without pose");
            }
        }

        available_.push(engine.get());
        engines_.push_back(std::move(engine));
    }

    LOG_INFO(kMod, "inference pool: " << n << " engine(s), "
                                      << threads_per_engine
                                      << " thread(s) each, pose "
                                      << (pose_enabled_ ? "on" : "off"));
}

InferencePool::~InferencePool() { shutdown(); }

void InferencePool::shutdown() {
    shutting_down_.store(true, std::memory_order_relaxed);
    available_.close();
}

std::vector<Detection> InferencePool::detect(const cv::Mat& bgr) {
    if (shutting_down_.load(std::memory_order_relaxed)) {
        return {};
    }

    // Blocking pop IS the concurrency limit. If every engine is busy this
    // thread waits, which is precisely the backpressure we want: it stops
    // eight cameras from starting eight simultaneous inferences on four cores.
    auto slot = available_.pop();
    if (!slot) {
        return {};  // pool shut down while we waited
    }

    Engine* engine = *slot;

    std::vector<Detection> result;
    try {
        result = engine->detector->detect(bgr);
    } catch (const std::exception& e) {
        LOG_ERROR(kMod, "detector threw: " << e.what());
        metrics::counter("pipeline.inference_errors").inc();
    }

    // Always return the engine, even after an exception, or the pool leaks a
    // slot per failure and eventually deadlocks with every camera waiting.
    available_.push(engine);
    return result;
}

std::vector<vision::PosedPerson> InferencePool::estimate_pose(const cv::Mat& bgr) {
    if (!pose_enabled_ || shutting_down_.load(std::memory_order_relaxed)) {
        return {};
    }

    auto slot = available_.pop();
    if (!slot) {
        return {};
    }

    Engine* engine = *slot;

    std::vector<vision::PosedPerson> result;
    try {
        if (engine->pose) {
            result = engine->pose->estimate(bgr);
        }
    } catch (const std::exception& e) {
        LOG_ERROR(kMod, "pose estimator threw: " << e.what());
        metrics::counter("pipeline.inference_errors").inc();
    }

    available_.push(engine);
    return result;
}

std::string InferencePool::describe() const {
    std::ostringstream oss;
    oss << engines_.size() << " engine(s)";
    if (!engines_.empty() && engines_[0]->detector) {
        oss << "\n    detector: " << engines_[0]->detector->describe();
    }
    if (!engines_.empty() && engines_[0]->pose) {
        oss << "\n    pose:     " << engines_[0]->pose->describe();
    }
    return oss.str();
}

// ---------------------------------------------------------------------------
// Pipeline
// ---------------------------------------------------------------------------
Pipeline::Pipeline(Config cfg) : cfg_{std::move(cfg)} {
    pool_ = std::make_unique<InferencePool>(cfg_.detector, cfg_.pose,
                                            cfg_.system.inference_workers,
                                            cfg_.system.inference_threads);

    bus_ = std::make_unique<alert::AlertBus>(cfg_.alert);
    bus_->configure_sinks_from_config();

    for (const auto& stream : cfg_.streams) {
        if (!stream.enabled) {
            LOG_INFO(kMod, "stream '" << stream.name << "' disabled — skipping");
            continue;
        }
        workers_.push_back(
            std::make_unique<StreamWorker>(stream, cfg_, *pool_, *bus_));
    }

    LOG_INFO(kMod, workers_.size() << " stream worker(s) constructed");
}

Pipeline::~Pipeline() { stop(); }

void Pipeline::start() {
    if (running_.exchange(true)) {
        return;
    }

    bus_->start();

    for (auto& w : workers_) {
        w->start();
    }

    if (cfg_.system.stats_interval_s > 0) {
        stats_thread_ = std::thread{[this] { stats_loop(); }};
    }

    LOG_INFO(kMod, "Argus running");
}

void Pipeline::stop() {
    if (!running_.exchange(false)) {
        return;
    }

    stop_requested_.store(true, std::memory_order_relaxed);

    LOG_INFO(kMod, "shutting down...");

    // Order matters. Stop producing before stopping consumers, so nothing is
    // left blocked waiting for input that will never arrive.
    for (auto& w : workers_) {
        w->stop();
    }

    if (pool_) {
        pool_->shutdown();
    }

    if (stats_thread_.joinable()) {
        stats_thread_.join();
    }

    // The alert bus is stopped LAST, and drains rather than discards: an alert
    // raised in the final second before shutdown is exactly the one worth
    // delivering.
    if (bus_) {
        bus_->stop();
    }

    LOG_INFO(kMod, "stopped");
    LOG_INFO(kMod, metrics::Registry::instance().render_text());
}

void Pipeline::request_stop() {
    stop_requested_.store(true, std::memory_order_relaxed);
}

void Pipeline::wait() {
    while (!stop_requested_.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds{200});
    }
    stop();
}

std::vector<StreamWorker::Snapshot> Pipeline::snapshots() const {
    std::vector<StreamWorker::Snapshot> out;
    out.reserve(workers_.size());
    for (const auto& w : workers_) {
        out.push_back(w->snapshot());
    }
    return out;
}

std::string Pipeline::status_table() const {
    std::ostringstream oss;

    oss << "\n  " << std::left << std::setw(16) << "camera"
        << std::setw(7)  << "state"
        << std::right << std::setw(10) << "frames"
        << std::setw(10) << "analysed"
        << std::setw(9)  << "dropped"
        << std::setw(8)  << "gate%"
        << std::setw(8)  << "tracks"
        << std::setw(8)  << "score"
        << std::setw(11) << "fusion"
        << std::setw(9)  << "audio"
        << std::setw(9)  << "roll KB" << "\n";
    oss << "  " << std::string(105, '-') << "\n";

    for (const auto& s : snapshots()) {
        oss << "  " << std::left << std::setw(16) << s.name.substr(0, 15)
            << std::setw(7) << (s.connected ? "up" : "DOWN")
            << std::right << std::setw(10) << s.frames_in
            << std::setw(10) << s.frames_analysed
            << std::setw(9)  << s.frames_dropped
            << std::setw(8)  << std::fixed << std::setprecision(0)
            << (s.motion_pass_rate * 100.0)
            << std::setw(8)  << s.active_tracks
            << std::setw(8)  << std::setprecision(2) << s.threat_score
            << std::setw(11) << s.fusion_state
            << std::setw(9)  << std::setprecision(0) << s.audio_level_dbfs
            << std::setw(9)  << s.preroll_kb << "\n";
    }

    if (bus_) {
        oss << "\n  alerts delivered: " << bus_->delivered()
            << "   failed: " << bus_->failed()
            << "   queued: " << bus_->pending() << "\n";
    }

    return oss.str();
}

void Pipeline::stats_loop() {
    const auto interval = std::chrono::seconds{cfg_.system.stats_interval_s};
    auto next = Clock::now() + interval;

    while (running_.load(std::memory_order_relaxed) &&
           !stop_requested_.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds{250});
        if (Clock::now() < next) {
            continue;
        }
        next = Clock::now() + interval;

        std::cout << status_table() << std::flush;
        std::cout << metrics::Registry::instance().render_text() << std::flush;
    }
}

// ---------------------------------------------------------------------------
// Debug viewer
// ---------------------------------------------------------------------------
void Pipeline::run_viewer() {
#if defined(ARGUS_WITH_VIEWER)
    LOG_INFO(kMod, "viewer: press 'q' or ESC to quit, 's' for stats");

    for (const auto& w : workers_) {
        cv::namedWindow(w->config().name, cv::WINDOW_NORMAL);
        cv::resizeWindow(w->config().name, 800, 450);
    }

    while (!stop_requested_.load(std::memory_order_relaxed)) {
        for (const auto& w : workers_) {
            cv::Mat img = w->latest_overlay();
            if (!img.empty()) {
                cv::imshow(w->config().name, img);
            }
        }

        const int key = cv::waitKey(30);
        if (key == 'q' || key == 27) {
            request_stop();
            break;
        }
        if (key == 's') {
            std::cout << status_table() << std::flush;
        }
    }

    cv::destroyAllWindows();
#else
    LOG_WARN(kMod, "viewer not compiled in — rebuild with -DARGUS_BUILD_VIEWER=ON");
    wait();
#endif
}

}  // namespace argus::pipeline
