// ---------------------------------------------------------------------------
// argus/pipeline/pipeline.hpp
//
// Orchestration: how the pieces are wired together and how CPU is shared.
//
// THREADING MODEL — the part worth being able to draw on a whiteboard:
//
//   per camera:  1 ingest thread     (blocking network + decode)
//                1 analysis thread   (cascade, tracking, rules, fusion)
//   shared:      N inference slots   (the neural networks)
//                1 alert thread      (network uploads)
//                1 stats thread      (periodic metrics)
//
// Why ingest gets a dedicated thread per camera: reading from a socket blocks.
// One thread serving several cameras would stall all of them whenever any one
// went quiet.
//
// Why analysis is separate from ingest: so a slow frame never applies
// backpressure to the network reader. The decoder keeps draining the socket
// (which must happen, or the camera's buffer overflows and the stream corrupts)
// while the analyser drops frames it cannot keep up with.
//
// Why inference is a SHARED, LIMITED pool rather than per-camera: this is the
// key resource decision. Eight cameras each running inference freely on a
// 4-core CPU would spawn far more concurrent work than there are cores; they
// would all get slower together and total throughput would fall. Instead there
// are N inference slots, and a stream that wants one waits its turn. Total
// inference concurrency is bounded by design rather than by luck.
//
// The pool is implemented as a queue of available engines. Taking a slot is a
// pop; releasing it is a push. The queue's own blocking behaviour does the
// waiting, so no separate semaphore or condition variable is needed.
// ---------------------------------------------------------------------------
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "argus/alert/alert_bus.hpp"
#include "argus/alert/clip_writer.hpp"
#include "argus/audio/audio_analyzer.hpp"
#include "argus/core/bounded_queue.hpp"
#include "argus/core/config.hpp"
#include "argus/core/types.hpp"
#include "argus/fusion/fusion_engine.hpp"
#include "argus/geometry/ground_plane.hpp"
#include "argus/ingest/media_source.hpp"
#include "argus/temporal/rule_engine.hpp"
#include "argus/track/tracker.hpp"
#include "argus/vision/detector.hpp"
#include "argus/vision/motion_gate.hpp"
#include "argus/vision/pose_estimator.hpp"

namespace argus::pipeline {

// ---------------------------------------------------------------------------
// InferencePool
//
// A fixed number of neural network engines, shared by every camera.
// ---------------------------------------------------------------------------
class InferencePool {
public:
    InferencePool(const DetectorConfig& det_cfg, const PoseConfig& pose_cfg,
                  int num_engines, int threads_per_engine);
    ~InferencePool();

    InferencePool(const InferencePool&)            = delete;
    InferencePool& operator=(const InferencePool&) = delete;

    /// Borrow a detector, run it, return it. Blocks if every engine is busy —
    /// which is the intended backpressure, not a problem to be engineered away.
    [[nodiscard]] std::vector<Detection> detect(const cv::Mat& bgr);

    /// As above, for pose. Returns empty if pose is disabled.
    [[nodiscard]] std::vector<vision::PosedPerson> estimate_pose(const cv::Mat& bgr);

    [[nodiscard]] bool pose_available() const noexcept { return pose_enabled_; }

    [[nodiscard]] std::size_t size() const noexcept { return engines_.size(); }

    [[nodiscard]] std::string describe() const;

    void shutdown();

private:
    struct Engine {
        std::unique_ptr<vision::Detector>      detector;
        std::unique_ptr<vision::PoseEstimator> pose;
    };

    std::vector<std::unique_ptr<Engine>> engines_;

    /// Available engines. Popping takes one out of circulation; pushing returns
    /// it. The queue's blocking pop is the whole concurrency control.
    BoundedQueue<Engine*> available_;

    bool pose_enabled_{false};
    std::atomic<bool> shutting_down_{false};
};

// ---------------------------------------------------------------------------
// StreamWorker — everything belonging to one camera
// ---------------------------------------------------------------------------
class StreamWorker {
public:
    StreamWorker(StreamConfig cfg, const Config& global, InferencePool& pool,
                 alert::AlertBus& bus);
    ~StreamWorker();

    StreamWorker(const StreamWorker&)            = delete;
    StreamWorker& operator=(const StreamWorker&) = delete;

    void start();
    void stop();

    [[nodiscard]] const StreamConfig& config() const noexcept { return cfg_; }
    [[nodiscard]] bool connected() const;

    struct Snapshot {
        std::string   name;
        bool          connected{false};
        std::uint64_t frames_in{0};
        std::uint64_t frames_analysed{0};
        std::uint64_t frames_dropped{0};
        double        motion_pass_rate{0.0};
        std::size_t   active_tracks{0};
        float         threat_score{0.0F};
        std::string   fusion_state;
        float         audio_level_dbfs{-90.0F};
        std::size_t   preroll_kb{0};
    };

    [[nodiscard]] Snapshot snapshot() const;

    /// Most recent annotated frame, for the debug viewer. Empty if none yet.
    [[nodiscard]] cv::Mat latest_overlay() const;

private:
    void analysis_loop();
    void on_video(Frame&& frame);
    void on_audio(AudioChunk&& chunk);
    void on_packet(ingest::EncodedPacket&& packet);
    void process(const Frame& frame);
    void handle_alert(Alert alert, const Frame& frame);

    [[nodiscard]] cv::Mat render_overlay(const Frame& frame) const;
    [[nodiscard]] int local_hour() const;

    StreamConfig     cfg_;
    Config           global_;
    InferencePool&   pool_;
    alert::AlertBus& bus_;

    std::unique_ptr<ingest::MediaSource> source_;
    vision::MotionGate                   motion_;
    geometry::GroundPlane                ground_;
    track::Tracker                       tracker_;
    temporal::RuleEngine                 rules_;
    fusion::FusionEngine                 fusion_;
    std::unique_ptr<audio::AudioAnalyzer> audio_;
    alert::PreRollBuffer                 preroll_;
    alert::ClipWriter                    clips_;

    /// Frames waiting for analysis. Small and drop-oldest: a deep queue would
    /// only mean analysing older frames, which is worse than analysing fewer.
    BoundedQueue<Frame> frames_;

    /// Audio signals produced on the ingest thread, consumed by the analysis
    /// thread so the two branches meet in one place.
    BoundedQueue<Signal> audio_signals_;

    ingest::CodecInfo codec_{};

    std::thread       analysis_thread_;
    std::atomic<bool> running_{false};

    mutable std::mutex overlay_mutex_;
    cv::Mat            overlay_;

    std::atomic<std::uint64_t> frames_in_{0};
    std::atomic<std::uint64_t> frames_analysed_{0};

    /// The ground plane's uncalibrated fallback needs the ANALYSIS frame size,
    /// which is only known once a real frame arrives.
    bool image_size_known_{false};

    /// An alert whose clip cannot be written yet, because the footage after the
    /// trigger has not happened.
    struct PendingClip {
        Alert     alert;
        TimePoint write_at;   ///< when post-roll will have elapsed
    };

    /// Checked once per analysed frame. Kept small — one entry per alert in
    /// flight, and the fusion cooldown bounds how many that can be.
    std::vector<PendingClip> pending_clips_;

    void flush_due_clips(TimePoint now);
};

// ---------------------------------------------------------------------------
// Pipeline — the whole system
// ---------------------------------------------------------------------------
class Pipeline {
public:
    explicit Pipeline(Config cfg);
    ~Pipeline();

    Pipeline(const Pipeline&)            = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    void start();
    void stop();

    /// Block until stop() is called from another thread or a signal arrives.
    void wait();

    /// Ask the pipeline to shut down. Safe to call from a signal handler.
    void request_stop();

    [[nodiscard]] std::vector<StreamWorker::Snapshot> snapshots() const;

    /// Formatted status table, printed periodically and on demand.
    [[nodiscard]] std::string status_table() const;

    [[nodiscard]] const Config& config() const noexcept { return cfg_; }

    /// Show annotated video windows. Blocks the calling thread until 'q'.
    /// Only available when built with ARGUS_BUILD_VIEWER.
    void run_viewer();

private:
    void stats_loop();

    Config                                     cfg_;
    std::unique_ptr<InferencePool>             pool_;
    std::unique_ptr<alert::AlertBus>           bus_;
    std::vector<std::unique_ptr<StreamWorker>> workers_;

    std::thread       stats_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
};

}  // namespace argus::pipeline
