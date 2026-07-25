#include "argus/pipeline/pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <mutex>
#include <sstream>

#include <opencv2/imgproc.hpp>

#if defined(__linux__)
#  include <pthread.h>
#endif

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"
#include "argus/temporal/rule_engine.hpp"

namespace argus::pipeline {
namespace {

constexpr const char* kMod = "stream";

// Overlay colours (BGR).
const cv::Scalar kGreen {  80, 220, 100};
const cv::Scalar kAmber {  40, 180, 250};
const cv::Scalar kRed   {  60,  60, 240};
const cv::Scalar kWhite { 245, 245, 245};
const cv::Scalar kDark  {  30,  30,  30};
const cv::Scalar kZone  { 200, 120,  40};

cv::Scalar score_colour(float score) {
    if (score >= 0.62F) return kRed;
    if (score >= 0.35F) return kAmber;
    return kGreen;
}

/// Draw text with a filled backing box, so it stays readable over any footage.
void draw_label(cv::Mat& img, const std::string& text, cv::Point origin,
                const cv::Scalar& colour, double scale = 0.45) {
    int baseline = 0;
    const cv::Size sz =
        cv::getTextSize(text, cv::FONT_HERSHEY_SIMPLEX, scale, 1, &baseline);

    const cv::Rect bg{origin.x, origin.y - sz.height - 4, sz.width + 8,
                      sz.height + baseline + 4};
    cv::rectangle(img, bg & cv::Rect{0, 0, img.cols, img.rows}, kDark, cv::FILLED);
    cv::putText(img, text, cv::Point{origin.x + 4, origin.y - 2},
                cv::FONT_HERSHEY_SIMPLEX, scale, colour, 1, cv::LINE_AA);
}

/// COCO skeleton edges, for drawing a pose.
constexpr std::pair<KP, KP> kSkeleton[] = {
    {KP::LeftShoulder, KP::RightShoulder}, {KP::LeftShoulder, KP::LeftElbow},
    {KP::LeftElbow, KP::LeftWrist},        {KP::RightShoulder, KP::RightElbow},
    {KP::RightElbow, KP::RightWrist},      {KP::LeftShoulder, KP::LeftHip},
    {KP::RightShoulder, KP::RightHip},     {KP::LeftHip, KP::RightHip},
    {KP::LeftHip, KP::LeftKnee},           {KP::LeftKnee, KP::LeftAnkle},
    {KP::RightHip, KP::RightKnee},         {KP::RightKnee, KP::RightAnkle},
};

}  // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------
StreamWorker::StreamWorker(StreamConfig cfg, const Config& global,
                           InferencePool& pool, alert::AlertBus& bus)
    : cfg_{std::move(cfg)},
      global_{global},
      pool_{pool},
      bus_{bus},
      motion_{global.motion},
      ground_{cfg_.ground_plane},
      tracker_{global.tracker},
      rules_{global.rules},
      fusion_{global.fusion, cfg_.id},
      // Sized for pre-roll AND post-roll. The buffer has to still contain the
      // pre-trigger footage at the moment we write, which is postroll_s after
      // the alert — so it must span both.
      preroll_{global.alert.preroll_s + global.alert.postroll_s, 25.0},
      clips_{global.alert},
      // Deliberately shallow. Holding many frames only means analysing older
      // ones; under overload we want the newest frame, not a longer backlog.
      frames_{4, OverflowPolicy::DropOldest},
      audio_signals_{64, OverflowPolicy::DropOldest} {
    if (global.audio.enabled && cfg_.audio_enabled) {
        audio_ = std::make_unique<audio::AudioAnalyzer>(global.audio, cfg_.id);
    }

    LOG_INFO(kMod, "[" << cfg_.name << "] ground plane: " << ground_.describe());
}

StreamWorker::~StreamWorker() { stop(); }

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
void StreamWorker::start() {
    if (running_.exchange(true)) {
        return;
    }

    ingest::MediaSource::Callbacks cbs;
    cbs.on_video     = [this](Frame&& f) { on_video(std::move(f)); };
    cbs.on_audio     = [this](AudioChunk&& c) { on_audio(std::move(c)); };
    cbs.on_packet    = [this](ingest::EncodedPacket&& p) { on_packet(std::move(p)); };
    cbs.on_connected = [this](const ingest::CodecInfo& info) {
        codec_ = info;
        // The scene may have changed completely while we were disconnected, so
        // discard every piece of learned or accumulated state.
        motion_.reset();
        tracker_.reset();
        rules_.reset();
        fusion_.reset();
        preroll_.clear();
        if (audio_) {
            audio_->reset();
        }
        frames_.drain();
    };
    cbs.on_error = [this](const std::string& msg) {
        LOG_WARN(kMod, "[" << cfg_.name << "] " << msg);
    };

    source_ = std::make_unique<ingest::MediaSource>(cfg_, std::move(cbs));

    analysis_thread_ = std::thread{[this] { analysis_loop(); }};
    source_->start();

    LOG_INFO(kMod, "[" << cfg_.name << "] started");
}

void StreamWorker::stop() {
    if (!running_.exchange(false)) {
        return;
    }

    if (source_) {
        source_->stop();
    }

    frames_.close();
    audio_signals_.close();

    if (analysis_thread_.joinable()) {
        analysis_thread_.join();
    }

    LOG_INFO(kMod, "[" << cfg_.name << "] stopped");
}

bool StreamWorker::connected() const {
    return source_ && source_->connected();
}

// ---------------------------------------------------------------------------
// Ingest callbacks — these run on the MediaSource thread and must be fast
// ---------------------------------------------------------------------------
void StreamWorker::on_video(Frame&& frame) {
    frames_in_.fetch_add(1, std::memory_order_relaxed);

    // A failed push means the analysis thread is behind and the oldest frame
    // was discarded. That is the designed behaviour, not an error.
    if (!frames_.push(std::move(frame))) {
        metrics::counter("pipeline.frames_dropped").inc();
    }
}

void StreamWorker::on_audio(AudioChunk&& chunk) {
    if (!audio_) {
        return;
    }

    // Audio is analysed inline on the ingest thread. It is cheap enough
    // (roughly 0.3 ms per 32 ms of sound, about 1% of one core) that a separate
    // thread would cost more in context switches than it saves.
    const auto detections = audio_->process(chunk);
    if (detections.empty()) {
        return;
    }

    for (auto& sig : audio::AudioAnalyzer::to_signals(detections)) {
        audio_signals_.push(std::move(sig));
    }
}

void StreamWorker::on_packet(ingest::EncodedPacket&& packet) {
    preroll_.push(std::move(packet));
}

// ---------------------------------------------------------------------------
// The analysis thread
// ---------------------------------------------------------------------------
void StreamWorker::analysis_loop() {
#if defined(__linux__)
    const std::string name = ("argus-an-" + std::to_string(cfg_.id)).substr(0, 15);
    ::pthread_setname_np(::pthread_self(), name.c_str());
#endif

    while (running_.load(std::memory_order_relaxed)) {
        auto frame = frames_.pop_for(std::chrono::milliseconds{200});
        if (!frame) {
            continue;  // timeout, or closed
        }
        if (!frame->valid()) {
            continue;
        }

        try {
            process(*frame);
        } catch (const std::exception& e) {
            // One bad frame must never take down a camera. Log it, count it,
            // carry on with the next.
            LOG_ERROR(kMod, "[" << cfg_.name << "] analysis error: " << e.what());
            metrics::counter("pipeline.analysis_errors").inc();
        }
    }
}

void StreamWorker::process(const Frame& frame) {
    metrics::ScopedTimer total{metrics::histogram("pipeline.frame_total")};

    frames_analysed_.fetch_add(1, std::memory_order_relaxed);

    // The uncalibrated ground-plane fallback works in ANALYSIS-frame
    // coordinates, not source coordinates, so it has to wait for a real frame
    // rather than reading the codec header.
    if (!image_size_known_) {
        ground_.set_image_size(frame.width(), frame.height());
        image_size_known_ = true;
    }

    // ---- Cascade rung 1: did anything move? -------------------------------
    const auto motion = motion_.check(frame);

    std::vector<Detection> detections;

    // ---- Cascade rung 2: object detection ---------------------------------
    if (motion.should_run_detector) {
        detections = pool_.detect(frame.bgr);
    }

    // ---- Tracking ----------------------------------------------------------
    // Runs every frame, even when detection was skipped: the Kalman filters
    // still need to advance so a track's position estimate stays current
    // through the gap.
    tracker_.update(detections, frame.captured_at, ground_, global_.rules);

    // ---- Cascade rung 3: pose ---------------------------------------------
    if (pool_.pose_available() &&
        vision::PoseEstimator::should_run(global_.pose, detections,
                                          tracker_.closest_pair_distance_m())) {
        const auto people = pool_.estimate_pose(frame.bgr);
        if (!people.empty()) {
            std::vector<BBox> boxes;
            std::vector<Pose> poses;
            boxes.reserve(people.size());
            poses.reserve(people.size());
            for (const auto& p : people) {
                boxes.push_back(p.box);
                poses.push_back(p.pose);
            }
            tracker_.attach_poses(boxes, poses);
        }
    }

    // ---- Rules -------------------------------------------------------------
    const int hour = local_hour();
    const auto confirmed = tracker_.confirmed();

    std::vector<Signal> signals =
        rules_.evaluate(confirmed, cfg_.zones, frame.captured_at, hour);

    // ---- Merge the audio branch -------------------------------------------
    while (auto sig = audio_signals_.try_pop()) {
        signals.push_back(std::move(*sig));
    }

    // ---- Fusion ------------------------------------------------------------
    fusion::SceneContext ctx;
    ctx.people_in_frame = static_cast<int>(confirmed.size());
    ctx.local_hour      = hour;

    // If anyone is standing in an active zone, that zone's multiplier applies
    // to the whole scene score.
    for (const auto* t : confirmed) {
        for (const auto& z : cfg_.zones) {
            if (temporal::zone_active_at_hour(z, hour) &&
                temporal::point_in_polygon(t->feet(), z.polygon)) {
                ctx.in_restricted_zone = true;
                ctx.zone_multiplier = std::max(ctx.zone_multiplier, z.threat_multiplier);
            }
        }
    }

    auto alert = fusion_.update(signals, ctx, frame.captured_at);

    // ---- Overlay -----------------------------------------------------------
#if defined(ARGUS_WITH_VIEWER)
    {
        cv::Mat rendered = render_overlay(frame);
        const std::lock_guard lock{overlay_mutex_};
        overlay_ = std::move(rendered);
    }
#endif

    // ---- Alert -------------------------------------------------------------
    if (alert) {
        handle_alert(std::move(*alert), frame);
    }

    // Clips queued by earlier alerts become writable once their post-roll has
    // elapsed. Checked here rather than on a timer thread — this loop already
    // runs every analysed frame, and the check is a comparison against an empty
    // vector in the overwhelmingly common case.
    flush_due_clips(frame.captured_at);

    // End-to-end latency: how old the frame is by the time we have finished
    // deciding about it. This is THE number that matters, and it is measured
    // rather than estimated.
    metrics::histogram("pipeline.end_to_end").observe(frame.age_ms());
}

// ---------------------------------------------------------------------------
// Alert handling
// ---------------------------------------------------------------------------
void StreamWorker::handle_alert(Alert alert, const Frame& frame) {
    // The annotated frame at the trigger moment, so the notification shows what
    // fired rather than a bare picture.
    alert.snapshot = render_overlay(frame);
    alert.kind     = AlertKind::Initial;

    const bool want_clip =
        global_.alert.clips_enabled &&
        static_cast<int>(alert.severity) >=
            static_cast<int>(global_.alert.min_severity);

    // ---- Notify NOW --------------------------------------------------------
    // Deliberately before the clip exists. The guard should start moving on the
    // strength of the snapshot and the evidence; waiting for post-roll footage
    // would delay every notification by the full post-roll period.
    bus_.publish(alert);

    if (!want_clip || global_.alert.postroll_s <= 0.0) {
        // No post-roll wanted: the pre-roll buffer already holds everything, so
        // write immediately and follow up.
        if (want_clip) {
            PendingClip pc;
            pc.alert    = std::move(alert);
            pc.write_at = frame.captured_at;
            pending_clips_.push_back(std::move(pc));
        }
        return;
    }

    // ---- Queue the clip for later -----------------------------------------
    //
    // THE BUG THIS FIXES: the clip used to be written the instant the alert
    // fired, so it ended exactly at the trigger. You saw the two people walking
    // separately and the beginning of the approach — and then it stopped, right
    // before the part that actually mattered. An alert clip that omits the
    // event is close to useless.
    //
    // The pre-roll ring buffer keeps running regardless, so by the time this
    // deadline passes it holds pre-roll AND post-roll around the trigger.
    PendingClip pc;
    pc.alert = std::move(alert);
    pc.write_at =
        frame.captured_at + std::chrono::duration_cast<Clock::duration>(
                                std::chrono::duration<double>{global_.alert.postroll_s});

    pending_clips_.push_back(std::move(pc));

    LOG_DEBUG(kMod, "[" << cfg_.name << "] clip queued, writing in "
                        << global_.alert.postroll_s << "s");
}

void StreamWorker::flush_due_clips(TimePoint now) {
    if (pending_clips_.empty()) {
        return;
    }

    for (auto it = pending_clips_.begin(); it != pending_clips_.end();) {
        if (now < it->write_at) {
            ++it;
            continue;
        }

        Alert& a = it->alert;

        // Snapshot the buffer NOW. It contains the seconds before the trigger
        // and the seconds after, because it never stopped recording.
        const auto packets = preroll_.snapshot_playable();

        if (!packets.empty() && codec_.valid) {
            const std::string path = clips_.make_path(a, cfg_.name);
            if (clips_.write(packets, codec_, path)) {
                Alert followup;
                followup.stream_id = a.stream_id;
                followup.severity  = a.severity;
                followup.score     = a.score;
                followup.raised_at = a.raised_at;
                followup.wall_time = a.wall_time;
                followup.summary   = a.summary;
                followup.clip_path = path;
                followup.kind      = AlertKind::ClipFollowup;

                bus_.publish(std::move(followup));
            }
        } else {
            LOG_WARN(kMod, "[" << cfg_.name
                               << "] no playable footage for the queued clip");
        }

        it = pending_clips_.erase(it);
    }
}

// ---------------------------------------------------------------------------
// Overlay rendering
// ---------------------------------------------------------------------------
cv::Mat StreamWorker::render_overlay(const Frame& frame) const {
    cv::Mat img = frame.bgr.clone();
    if (img.empty()) {
        return img;
    }

    // ---- Zones -------------------------------------------------------------
    const int hour = local_hour();
    for (const auto& z : cfg_.zones) {
        if (z.polygon.size() < 3) {
            continue;
        }
        std::vector<cv::Point> pts;
        pts.reserve(z.polygon.size());
        for (const auto& p : z.polygon) {
            pts.emplace_back(static_cast<int>(p.x), static_cast<int>(p.y));
        }

        const bool active = temporal::zone_active_at_hour(z, hour);
        cv::polylines(img, pts, true, active ? kZone : cv::Scalar{110, 110, 110},
                      active ? 2 : 1, cv::LINE_AA);
        if (!pts.empty()) {
            draw_label(img, z.name, pts[0], active ? kZone : kWhite, 0.4);
        }
    }

    // ---- Tracks ------------------------------------------------------------
    for (const auto* t : tracker_.confirmed()) {
        const BBox b = t->box();
        const cv::Rect r = b.to_cv_rect() & cv::Rect{0, 0, img.cols, img.rows};
        if (r.width <= 0 || r.height <= 0) {
            continue;
        }

        // Colour by speed, so the picture itself communicates the physics.
        const double spd = t->speed_mps();
        cv::Scalar colour = kGreen;
        if (spd >= global_.rules.running_speed_mps) {
            colour = kRed;
        } else if (spd >= 1.8) {
            colour = kAmber;
        }

        cv::rectangle(img, r, colour, 2, cv::LINE_AA);

        std::ostringstream label;
        label << "#" << t->id();
        if (spd > 0.05) {
            label << "  " << std::fixed << std::setprecision(1) << spd << " m/s";
        }
        draw_label(img, label.str(), cv::Point{r.x, r.y}, colour);

        // Feet point — the anchor everything ground-plane is computed from.
        const PixelPoint f = t->feet();
        cv::circle(img, cv::Point{static_cast<int>(f.x), static_cast<int>(f.y)}, 3,
                   colour, cv::FILLED, cv::LINE_AA);

        // Pose skeleton, when one is attached.
        if (t->has_pose()) {
            const Pose& p = t->pose();
            for (const auto& [a, b2] : kSkeleton) {
                const Keypoint& ka = p.at(a);
                const Keypoint& kb = p.at(b2);
                if (ka.score < 0.3F || kb.score < 0.3F) {
                    continue;
                }
                cv::line(img,
                         cv::Point{static_cast<int>(ka.x), static_cast<int>(ka.y)},
                         cv::Point{static_cast<int>(kb.x), static_cast<int>(kb.y)},
                         kWhite, 1, cv::LINE_AA);
            }
        }
    }

    // ---- Status bar --------------------------------------------------------
    const float score = fusion_.score();
    const int bar_h = 26;
    cv::rectangle(img, cv::Rect{0, 0, img.cols, bar_h}, kDark, cv::FILLED);

    std::ostringstream status;
    status << cfg_.name << "   score " << std::fixed << std::setprecision(2)
           << score << "   " << fusion::to_string(fusion_.state())
           << "   tracks " << tracker_.confirmed().size()
           << "   gate " << std::setprecision(0) << (motion_.pass_rate() * 100.0)
           << "%";
    if (audio_) {
        status << "   audio " << std::setprecision(0)
               << audio_->current_level_dbfs() << " dB";
    }

    cv::putText(img, status.str(), cv::Point{8, 18}, cv::FONT_HERSHEY_SIMPLEX,
                0.45, score_colour(score), 1, cv::LINE_AA);

    // Threat meter along the top edge.
    const int meter_w = static_cast<int>(static_cast<float>(img.cols) * score);
    cv::rectangle(img, cv::Rect{0, bar_h, meter_w, 3}, score_colour(score),
                  cv::FILLED);

    return img;
}

cv::Mat StreamWorker::latest_overlay() const {
    const std::lock_guard lock{overlay_mutex_};
    return overlay_.clone();
}

int StreamWorker::local_hour() const {
    const std::time_t t = WallClock::to_time_t(WallClock::now());
    std::tm tm_buf{};
#if defined(_WIN32)
    ::localtime_s(&tm_buf, &t);
#else
    ::localtime_r(&t, &tm_buf);
#endif
    return tm_buf.tm_hour;
}

// ---------------------------------------------------------------------------
// Stats
// ---------------------------------------------------------------------------
StreamWorker::Snapshot StreamWorker::snapshot() const {
    Snapshot s;
    s.name             = cfg_.name;
    s.connected        = connected();
    s.frames_in        = frames_in_.load(std::memory_order_relaxed);
    s.frames_analysed  = frames_analysed_.load(std::memory_order_relaxed);
    s.frames_dropped   = frames_.dropped();
    s.motion_pass_rate = motion_.pass_rate();
    s.active_tracks    = tracker_.confirmed().size();
    s.threat_score     = fusion_.score();
    s.fusion_state     = fusion::to_string(fusion_.state());
    s.audio_level_dbfs = audio_ ? audio_->current_level_dbfs() : -90.0F;
    s.preroll_kb       = preroll_.bytes() / 1024;
    return s;
}

}  // namespace argus::pipeline
