// ---------------------------------------------------------------------------
// argus/core/types.hpp
//
// The vocabulary of the system. Every module speaks in these types, so this
// header is the one place to look to understand what flows through Argus.
//
// Plain English: this file defines the "nouns" of the project — a frame, a
// detection, a person's skeleton, a position on the floor. Everything else is
// verbs acting on these.
// ---------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

namespace argus {

// ---------------------------------------------------------------------------
// Time
//
// Two different clocks, deliberately:
//
//   Clock (steady_clock)  - measures *durations*. Never jumps backwards, immune
//                           to NTP corrections and daylight saving. This is what
//                           every latency number in Argus is built on.
//   WallClock (system_clock) - the actual date and time. Only used for human-
//                           readable stamps in alerts and filenames.
//
// Mixing these up is a classic bug: measure latency with a wall clock and an
// NTP sync mid-measurement can hand you a negative duration.
// ---------------------------------------------------------------------------
using Clock     = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using WallClock = std::chrono::system_clock;

using Millis  = std::chrono::duration<double, std::milli>;
using Seconds = std::chrono::duration<double>;

/// Milliseconds elapsed between two steady-clock points.
[[nodiscard]] inline double ms_between(TimePoint a, TimePoint b) noexcept {
    return std::chrono::duration_cast<Millis>(b - a).count();
}

/// Milliseconds elapsed since `t`.
[[nodiscard]] inline double ms_since(TimePoint t) noexcept {
    return ms_between(t, Clock::now());
}

// ---------------------------------------------------------------------------
// Identifiers
// ---------------------------------------------------------------------------
using StreamId = std::uint32_t;  ///< which camera
using FrameId  = std::uint64_t;  ///< monotonically increasing per stream
using TrackId  = std::uint64_t;  ///< a person, followed across frames

inline constexpr TrackId kInvalidTrack = 0;

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

/// A point in image space. Units: pixels.
struct PixelPoint {
    float x{0.0F};
    float y{0.0F};
};

/// A point on the physical floor plane. Units: metres.
///
/// This is the whole reason Argus generalises across cameras. A threshold
/// expressed in pixels is meaningless on a different lens or mounting height;
/// a threshold expressed in metres per second means the same thing everywhere.
struct GroundPoint {
    double x{0.0};
    double y{0.0};

    [[nodiscard]] double distance_to(const GroundPoint& o) const noexcept {
        const double dx = x - o.x;
        const double dy = y - o.y;
        return std::sqrt(dx * dx + dy * dy);
    }
};

/// Axis-aligned bounding box in image space: top-left corner plus size.
struct BBox {
    float x{0.0F};  ///< left edge, pixels
    float y{0.0F};  ///< top edge, pixels
    float w{0.0F};  ///< width, pixels
    float h{0.0F};  ///< height, pixels

    [[nodiscard]] float right()  const noexcept { return x + w; }
    [[nodiscard]] float bottom() const noexcept { return y + h; }
    [[nodiscard]] float area()   const noexcept { return w * h; }

    [[nodiscard]] PixelPoint center() const noexcept {
        return {x + w * 0.5F, y + h * 0.5F};
    }

    /// The "feet point": bottom-centre of the box.
    ///
    /// For a standing person this is roughly where they touch the floor, which
    /// is the only part of them whose position on the ground plane is knowable
    /// from a single camera. The box *centre* sits at torso height and floats
    /// in mid-air, so using it for ground-plane maths puts people metres away
    /// from where they actually are.
    [[nodiscard]] PixelPoint feet() const noexcept {
        return {x + w * 0.5F, y + h};
    }

    /// Intersection-over-Union: the standard overlap measure between two boxes.
    /// 1.0 means identical, 0.0 means no overlap at all.
    [[nodiscard]] float iou(const BBox& o) const noexcept {
        const float ix0 = std::max(x, o.x);
        const float iy0 = std::max(y, o.y);
        const float ix1 = std::min(right(), o.right());
        const float iy1 = std::min(bottom(), o.bottom());

        const float iw = ix1 - ix0;
        const float ih = iy1 - iy0;
        if (iw <= 0.0F || ih <= 0.0F) {
            return 0.0F;
        }

        const float inter = iw * ih;
        const float uni   = area() + o.area() - inter;
        return uni > 0.0F ? inter / uni : 0.0F;
    }

    [[nodiscard]] cv::Rect to_cv_rect() const noexcept {
        return cv::Rect{cv::Point{static_cast<int>(std::lround(x)),
                                  static_cast<int>(std::lround(y))},
                        cv::Size{static_cast<int>(std::lround(w)),
                                 static_cast<int>(std::lround(h))}};
    }

    /// Clamp the box to lie inside an image of the given size.
    void clip_to(int img_w, int img_h) noexcept {
        const float fw = static_cast<float>(img_w);
        const float fh = static_cast<float>(img_h);
        const float x1 = std::clamp(x, 0.0F, fw);
        const float y1 = std::clamp(y, 0.0F, fh);
        const float x2 = std::clamp(right(),  0.0F, fw);
        const float y2 = std::clamp(bottom(), 0.0F, fh);
        x = x1;
        y = y1;
        w = std::max(0.0F, x2 - x1);
        h = std::max(0.0F, y2 - y1);
    }
};

// ---------------------------------------------------------------------------
// Detection
// ---------------------------------------------------------------------------

/// COCO class indices we care about. The detector knows 80 classes; a security
/// system needs a handful.
enum class ObjectClass : int {
    Person     = 0,
    Bicycle    = 1,
    Car        = 2,
    Motorcycle = 3,
    Bus        = 5,
    Truck      = 7,
    Backpack   = 24,
    Handbag    = 26,
    Suitcase   = 28,
    Knife      = 43,
    Unknown    = -1,
};

struct Detection {
    BBox  box{};
    float score{0.0F};                        ///< detector confidence, 0..1
    ObjectClass cls{ObjectClass::Unknown};
};

// ---------------------------------------------------------------------------
// Pose
//
// The pose model returns 17 body landmarks in the COCO convention. Knowing
// where someone's wrists, hips and ankles are is what lets us tell a fall from
// a crouch, or a swing from a wave.
// ---------------------------------------------------------------------------
enum class KP : std::size_t {
    Nose = 0,
    LeftEye, RightEye, LeftEar, RightEar,
    LeftShoulder, RightShoulder,
    LeftElbow, RightElbow,
    LeftWrist, RightWrist,
    LeftHip, RightHip,
    LeftKnee, RightKnee,
    LeftAnkle, RightAnkle,
    Count
};

inline constexpr std::size_t kNumKeypoints = static_cast<std::size_t>(KP::Count);

struct Keypoint {
    float x{0.0F};
    float y{0.0F};
    float score{0.0F};  ///< visibility/confidence; low means occluded or guessed
};

struct Pose {
    std::array<Keypoint, kNumKeypoints> kp{};

    [[nodiscard]] const Keypoint& at(KP k) const noexcept {
        return kp[static_cast<std::size_t>(k)];
    }
    [[nodiscard]] Keypoint& at(KP k) noexcept {
        return kp[static_cast<std::size_t>(k)];
    }

    /// Mean confidence across all landmarks — a quick "do I trust this pose?".
    [[nodiscard]] float mean_score() const noexcept {
        float s = 0.0F;
        for (const auto& k : kp) {
            s += k.score;
        }
        return s / static_cast<float>(kNumKeypoints);
    }
};

// ---------------------------------------------------------------------------
// Frame
//
// One decoded picture from one camera, plus the metadata needed to reason about
// it. cv::Mat is reference-counted, so passing a Frame by value through queues
// copies a pointer and a few integers, not the pixels.
// ---------------------------------------------------------------------------
struct Frame {
    StreamId  stream_id{0};
    FrameId   seq{0};
    TimePoint captured_at{};   ///< steady clock, stamped the instant it was decoded
    std::int64_t pts_us{0};    ///< presentation timestamp from the stream itself
    cv::Mat   bgr;             ///< the actual image, 8-bit BGR

    [[nodiscard]] bool valid() const noexcept { return !bgr.empty(); }
    [[nodiscard]] int  width()  const noexcept { return bgr.cols; }
    [[nodiscard]] int  height() const noexcept { return bgr.rows; }

    /// How long ago this frame was captured. Our end-to-end latency measure.
    [[nodiscard]] double age_ms() const noexcept { return ms_since(captured_at); }
};

// ---------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------

/// A block of mono PCM audio, already resampled to the analysis rate.
struct AudioChunk {
    StreamId  stream_id{0};
    TimePoint captured_at{};
    int       sample_rate{16000};
    std::vector<float> samples;  ///< mono, normalised to [-1, 1]
};

enum class AudioEvent : int {
    None = 0,
    Scream,
    GlassBreak,
    Impact,       ///< a bang: door slam, object dropped, gunshot-like transient
    RaisedVoice,
    Count
};

[[nodiscard]] const char* to_string(AudioEvent e) noexcept;
[[nodiscard]] const char* to_string(ObjectClass c) noexcept;

// ---------------------------------------------------------------------------
// Threat vocabulary
// ---------------------------------------------------------------------------

/// The individual behaviours Argus can recognise. These are *signals*, not
/// verdicts — the fusion engine decides what a combination of them means.
enum class SignalType : int {
    Running = 0,        ///< movement above a walking speed threshold
    RapidApproach,      ///< two people closing distance fast
    Fall,               ///< rapid vertical drop, then stillness
    Loitering,          ///< present in a small area for a long time
    Crowding,           ///< several people converging on one point
    ErraticMotion,      ///< high-frequency limb movement: struggling, flailing
    ZoneIntrusion,      ///< entered an operator-defined restricted polygon
    Tailgating,         ///< following closely behind another person
    AudioScream,
    AudioGlassBreak,
    AudioImpact,
    Count
};

[[nodiscard]] const char* to_string(SignalType s) noexcept;

/// One piece of evidence, produced by the temporal engine or audio analyser.
struct Signal {
    SignalType type{SignalType::Count};
    float      strength{0.0F};   ///< 0..1, how strongly this fired
    TrackId    subject{kInvalidTrack};
    TrackId    object{kInvalidTrack};  ///< the other party, for pairwise signals
    TimePoint  at{};
    std::string detail;          ///< human-readable, e.g. "4.1 m/s"
};

/// Alert severity, decided by the fusion engine.
enum class Severity : int {
    Info = 0,   ///< logged, not sent
    Low,
    Medium,
    High,
    Critical,
};

[[nodiscard]] const char* to_string(Severity s) noexcept;

/// Alerts are delivered in two stages, and the reason is latency.
///
/// The clip must contain what happened AFTER the trigger — an alert clip that
/// stops at the moment of the alert shows you the run-up and never the event,
/// which is close to useless. But waiting for that footage before notifying
/// anybody would delay the notification by the whole post-roll period.
///
/// So the notification goes out immediately with an annotated still, and the
/// clip follows a few seconds later once the footage exists. The guard starts
/// moving on the first message and has the video by the time they arrive.
enum class AlertKind : int {
    /// Fired the instant the threshold was crossed. Carries the snapshot and
    /// the evidence; no clip yet.
    Initial = 0,

    /// Sent once post-roll has elapsed and the clip has been written. Carries
    /// the clip path and nothing else new.
    ClipFollowup,
};

/// The final output of the whole pipeline.
struct Alert {
    StreamId    stream_id{0};
    Severity    severity{Severity::Low};
    float       score{0.0F};             ///< fused confidence 0..1
    TimePoint   raised_at{};
    WallClock::time_point wall_time{};
    std::vector<Signal> evidence;        ///< why we fired — every contributing signal
    std::string summary;                 ///< one-line human description
    cv::Mat     snapshot;                ///< annotated still at the trigger moment
    std::string clip_path;               ///< filled in once the clip is written
    AlertKind   kind{AlertKind::Initial};
};

}  // namespace argus
