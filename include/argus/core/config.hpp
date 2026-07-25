// ---------------------------------------------------------------------------
// argus/core/config.hpp
//
// Every knob in Argus, in one place, loaded from a JSON file.
//
// Plain English: nothing that a site operator might need to change is buried in
// the code. Camera URLs, how fast counts as "running", how long counts as
// "loitering", where the restricted zones are — all of it lives in a text file
// you can edit without a compiler.
//
// Notice that almost every threshold is expressed in SI units: metres, metres
// per second, seconds. That is deliberate and it is the point of the ground-
// plane work. A threshold in pixels is a property of one camera's lens and
// mounting height; a threshold in metres per second is a property of human
// beings, and transfers to every camera unchanged.
// ---------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "argus/core/types.hpp"

namespace argus {

// ---------------------------------------------------------------------------
// System-wide
// ---------------------------------------------------------------------------
struct SystemConfig {
    std::string log_level{"info"};
    std::string log_file;                ///< empty = console only

    /// Threads ONNX Runtime may use per inference call. On a 4-core machine,
    /// 2 leaves room for decoding to proceed in parallel. More is not better:
    /// past a point the threads spend their time synchronising.
    int inference_threads{2};

    /// Size of the shared inference worker pool. Distinct from the above —
    /// this is how many frames can be *in* inference simultaneously.
    int inference_workers{2};

    /// HTTP port serving /metrics and /healthz. 0 disables the server.
    int metrics_port{9090};

    /// Print the metrics table to the console every N seconds. 0 disables.
    int stats_interval_s{10};
};

// ---------------------------------------------------------------------------
// Stage 1 of the cascade: motion gate
// ---------------------------------------------------------------------------
struct MotionGateConfig {
    bool enabled{true};

    /// Resolution the motion check runs at. Tiny on purpose — we only need to
    /// know *whether* something moved, not what. At 160x90 the whole check is
    /// well under a millisecond.
    int width{160};
    int height{90};

    /// A pixel must change by more than this (0-255) to count as moving.
    /// Too low and sensor noise triggers it; too high and slow movement is
    /// missed.
    int pixel_threshold{18};

    /// Fraction of the frame that must be moving to wake the detector.
    /// 0.0008 ≈ 12 pixels of a 160x90 image — roughly a person at distance.
    double min_area_fraction{0.0008};

    /// Even with no motion at all, run the detector this often anyway. Insurance
    /// against a person standing perfectly still, and against the background
    /// model drifting.
    double forced_interval_s{2.0};

    /// How fast the background model adapts, 0..1. Higher forgets faster —
    /// good for changing light, bad because a slow-moving person gets absorbed
    /// into the background.
    double background_learning_rate{0.02};
};

// ---------------------------------------------------------------------------
// Stage 2: object detection
// ---------------------------------------------------------------------------
struct DetectorConfig {
    std::string model_path{"models/yolov8n.onnx"};

    /// Network input is square. 416 rather than 640 costs some accuracy on
    /// small distant objects and buys roughly 2.4x speed — the right trade on
    /// a 15 W laptop CPU. Must be a multiple of 32.
    int input_size{416};

    float confidence_threshold{0.35F};
    float nms_iou_threshold{0.45F};

    /// Ignore anything smaller than this fraction of frame height. Filters out
    /// the speckle detections that appear at the horizon.
    float min_box_height_fraction{0.02F};

    /// COCO class ids to keep. Default: person only. Add 2 (car), 43 (knife)
    /// etc. per site.
    std::vector<int> classes_of_interest{0};

    int max_detections{100};
};

// ---------------------------------------------------------------------------
// Stage 3: pose estimation
// ---------------------------------------------------------------------------
struct PoseConfig {
    bool enabled{true};
    std::string model_path{"models/yolov8n-pose.onnx"};
    int   input_size{256};
    float keypoint_threshold{0.30F};

    /// Pose only runs when the situation warrants it — this is the third rung
    /// of the cascade. Both conditions gate it:
    int   min_people_in_frame{1};      ///< at least this many detections
    float trigger_proximity_m{4.0F};   ///< or two people within this distance

    /// Skip pose on people smaller than this — keypoints on a 30-pixel-tall
    /// person are noise, and acting on noise is worse than abstaining.
    float min_person_height_px{80.0F};
};

// ---------------------------------------------------------------------------
// Tracking
// ---------------------------------------------------------------------------
struct TrackerConfig {
    /// Minimum IoU for a detection to be considered the same object as an
    /// existing track.
    float iou_match_threshold{0.25F};

    /// Frames a track survives without being matched before deletion. At 12 fps
    /// this is ~2.5 seconds of occlusion tolerance — enough to walk behind a
    /// pillar without losing identity.
    int max_age_frames{30};

    /// Consecutive matches before a track is considered real and reported.
    /// Suppresses one-frame false detections.
    int min_hits{3};

    /// Kalman filter noise parameters. Process noise = how much we expect the
    /// target to deviate from constant velocity; measurement noise = how much
    /// we distrust the detector's box.
    double process_noise{1.0};
    double measurement_noise{10.0};
};

// ---------------------------------------------------------------------------
// Ground plane
// ---------------------------------------------------------------------------

/// One image point paired with its real-world floor position.
/// Produced by `argus_calibrate`, which lets you click four points on a floor.
struct GroundPointPair {
    PixelPoint  image;    ///< pixels
    GroundPoint world;    ///< metres
};

struct GroundPlaneConfig {
    bool enabled{false};

    /// Exactly four correspondences define a homography. More than four is
    /// allowed and improves accuracy via least-squares fitting.
    std::vector<GroundPointPair> correspondences;

    /// Reject any computed position further than this from the camera —
    /// homographies become numerically unstable near the horizon, where a
    /// one-pixel error maps to hundreds of metres.
    double max_valid_distance_m{60.0};

    /// Without calibration, Argus falls back to estimating scale from human
    /// height: a detection box's height in pixels versus this assumed real
    /// height gives a rough metres-per-pixel. Much less accurate than a proper
    /// homography, but it degrades gracefully instead of failing.
    double assumed_person_height_m{1.70};
};

// ---------------------------------------------------------------------------
// Zones
// ---------------------------------------------------------------------------
struct ZoneConfig {
    std::string name{"restricted"};

    /// Polygon vertices in image space. Containment is tested against the
    /// person's feet point, not the box centre.
    std::vector<PixelPoint> polygon;

    /// Zone is only active between these hours (24 h clock, local time).
    /// start > end wraps midnight, e.g. 22 -> 6.
    int active_from_hour{0};
    int active_to_hour{24};

    /// How much being in this zone amplifies the fused threat score.
    /// 1.0 = no effect; 2.0 = doubles it.
    float threat_multiplier{1.5F};

    /// If true, mere presence raises an alert. Most zones should leave this
    /// false and act only as context — that is the fix for the original
    /// design's biggest weakness.
    bool alert_on_entry{false};
};

// ---------------------------------------------------------------------------
// Temporal rules — the interpretable brain
//
// Every one of these is a physical quantity you can defend in a sentence.
// ---------------------------------------------------------------------------
struct RulesConfig {
    // --- Running -----------------------------------------------------------
    bool   running_enabled{true};
    double running_speed_mps{3.0};        ///< brisk walk ~1.8, jog ~3, sprint ~7
    double running_sustain_s{0.6};        ///< must hold, so noise cannot trigger it

    // --- Rapid approach ----------------------------------------------------
    bool   approach_enabled{true};
    double approach_closing_speed_mps{2.0};
    double approach_trigger_distance_m{6.0};
    double approach_min_closing_m{2.0};   ///< total distance that must be closed

    /// Above this, the measurement is not believable and is treated as a
    /// tracking artifact rather than an event.
    ///
    /// Two people sprinting directly at each other close at roughly 14 m/s, so
    /// this is not a limit on human speed — it is a filter for the case where
    /// the tracker briefly confused two identities and computed a teleport.
    /// Without it, one bad frame produces a maximum-strength signal.
    double approach_max_closing_mps{9.0};

    /// Both tracks must have existed at least this long before their relative
    /// motion is trusted. A track three frames old has no reliable history to
    /// difference against, and differencing it produces nonsense.
    double approach_min_track_age_s{1.0};

    // --- Fall --------------------------------------------------------------
    bool   fall_enabled{true};
    double fall_drop_m{0.7};              ///< vertical drop of the body centre
    double fall_window_s{0.7};            ///< ...within this long
    double fall_stillness_s{2.0};         ///< then motionless this long
    double fall_stillness_speed_mps{0.3}; ///< "motionless" means below this

    // --- Loitering ---------------------------------------------------------
    bool   loiter_enabled{true};
    double loiter_radius_m{3.0};          ///< stayed within this circle...
    double loiter_duration_s{180.0};      ///< ...for this long

    // --- Crowding ----------------------------------------------------------
    //
    // Density alone is NOT the signal. A queue, a bus stop and a busy corridor
    // are all dense, and none of them is an incident. What matters is a group
    // CLOSING ON one point, so all of the conditions below must hold together.
    bool   crowd_enabled{true};
    int    crowd_min_people{4};        ///< how many within the radius
    double crowd_radius_m{2.5};        ///< how close counts as "together"
    double crowd_window_s{3.0};        ///< interval over which convergence is measured
    double crowd_convergence_mps{0.4}; ///< mean inward speed required
    double crowd_min_shrink_m{1.0};    ///< and total tightening required

    // --- Erratic motion (struggling, flailing) -----------------------------
    bool   erratic_enabled{true};
    double erratic_limb_speed_mps{2.5};   ///< wrist/ankle speed in world units
    double erratic_window_s{1.5};
    int    erratic_min_reversals{4};      ///< direction changes in the window

    // --- Tailgating --------------------------------------------------------
    bool   tailgate_enabled{true};
    double tailgate_distance_m{1.5};
    double tailgate_duration_s{3.0};

    /// Speed estimates are noisy frame to frame. We smooth them with an
    /// exponential moving average; this is its weight on the newest sample.
    /// Lower = smoother but laggier.
    double velocity_smoothing_alpha{0.4};

    /// Sliding window of track history retained for kinematics, in seconds.
    double history_window_s{10.0};
};

// ---------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------
struct AudioConfig {
    bool enabled{true};

    int sample_rate{16000};       ///< speech/scream energy lives below 8 kHz
    int frame_size{512};          ///< FFT window, 32 ms at 16 kHz
    int hop_size{256};            ///< 50% overlap between windows
    int n_mels{40};               ///< mel filterbank resolution
    int context_frames{32};       ///< ~0.5 s of context per classification

    std::string model_path{"models/audio_events.json"};

    float scream_threshold{0.65F};
    float glass_threshold{0.70F};
    float impact_threshold{0.75F};

    /// Ignore anything quieter than this (dBFS). Stops the classifier
    /// hallucinating events in near-silence.
    float noise_floor_dbfs{-55.0F};

    /// After firing, suppress the same audio event for this long.
    double refractory_s{3.0};
};

// ---------------------------------------------------------------------------
// Fusion
// ---------------------------------------------------------------------------
struct FusionConfig {
    /// Weight of each signal type in the fused score. Index by SignalType.
    /// Defaults are set in the .cpp; a fall is worth more than loitering.
    std::vector<float> signal_weights;

    /// Evidence decays over this long. A signal from 30 seconds ago should not
    /// still be propping up a score.
    double evidence_window_s{20.0};
    double evidence_half_life_s{6.0};

    // --- Context multipliers ------------------------------------------------
    /// Night-time amplification, and the hours it applies to.
    float night_multiplier{1.4F};
    int   night_from_hour{21};
    int   night_to_hour{6};

    /// Being the only two people in view is more concerning than being in a
    /// crowd. Applied when the number of people in frame is at or below
    /// isolation_max_people.
    float isolation_multiplier{1.3F};
    int   isolation_max_people{2};

    /// Conversely, a busy scene damps the score.
    float crowd_damping{0.8F};
    int   crowd_damping_min_people{8};

    // --- Hysteresis ---------------------------------------------------------
    // Two thresholds, not one. The score must climb above `raise_threshold` to
    // fire, but only falls back below `clear_threshold` to reset. The gap
    // between them is what stops an alert stuttering on and off when the score
    // hovers at the boundary — exactly like a thermostat's deadband.
    float raise_threshold{0.62F};
    float clear_threshold{0.38F};

    /// The score must stay above raise_threshold this long before firing.
    /// Costs a little latency, buys a lot of false-positive suppression.
    double raise_sustain_s{0.5};

    /// After an alert on a stream, stay quiet this long unless severity rises.
    double cooldown_s{45.0};

    // --- Severity bands -----------------------------------------------------
    float severity_medium_at{0.70F};
    float severity_high_at{0.82F};
    float severity_critical_at{0.92F};
};

// ---------------------------------------------------------------------------
// Alerting
// ---------------------------------------------------------------------------
struct AlertConfig {
    bool console_enabled{true};

    // --- Telegram -----------------------------------------------------------
    bool        telegram_enabled{false};
    std::string telegram_bot_token;    ///< keep out of version control
    std::string telegram_chat_id;

    // --- Clips --------------------------------------------------------------
    bool        clips_enabled{true};
    std::string clip_directory{"clips"};

    /// Seconds of history included before the trigger. The whole reason the
    /// pre-roll ring buffer exists.
    double preroll_s{10.0};

    /// Seconds recorded after the trigger.
    double postroll_s{8.0};

    /// Cap on disk usage; oldest clips are deleted first.
    double max_clip_storage_gb{5.0};

    /// Minimum severity that produces a clip and a notification.
    Severity min_severity{Severity::Medium};

    /// Webhook POSTed with the alert as JSON. Empty disables.
    std::string webhook_url;
};

// ---------------------------------------------------------------------------
// A single camera
// ---------------------------------------------------------------------------
struct StreamConfig {
    StreamId    id{0};
    std::string name{"camera"};

    /// rtsp://... , /path/to/file.mp4 , or a v4l2 device path.
    /// Point this at a camera's *substream* — real IP cameras publish a
    /// low-resolution stream specifically for analytics.
    std::string url;

    bool enabled{true};

    /// Analysis rate. Frames arriving faster than this are dropped at the
    /// decoder, before any expensive work happens. 10-12 fps is ample for
    /// human-scale events and saves enormous CPU versus 30.
    int target_fps{12};

    /// Frames are downscaled to this width before analysis. 0 = leave alone.
    int analysis_width{640};

    /// Seconds to wait before reconnecting after the stream drops.
    double reconnect_delay_s{3.0};

    /// When the source is a local file, consume it at its natural frame rate
    /// instead of as fast as the disk allows.
    ///
    /// This matters more than it looks. Without it, a 30 fps recording is read
    /// at maybe 800 fps, the pipeline never experiences realistic pressure, and
    /// every latency number you measure is a fantasy. The benchmark harness
    /// turns this off deliberately, to measure raw throughput.
    bool realtime_file_playback{true};

    bool audio_enabled{true};

    GroundPlaneConfig       ground_plane;
    std::vector<ZoneConfig> zones;
};

// ---------------------------------------------------------------------------
// Root
// ---------------------------------------------------------------------------
struct Config {
    SystemConfig     system;
    MotionGateConfig motion;
    DetectorConfig   detector;
    PoseConfig       pose;
    TrackerConfig    tracker;
    RulesConfig      rules;
    AudioConfig      audio;
    FusionConfig     fusion;
    AlertConfig      alert;
    std::vector<StreamConfig> streams;

    /// Load from a JSON file. Throws std::runtime_error with a message naming
    /// the offending field on malformed input.
    static Config load(const std::string& path);

    /// Parse from an in-memory JSON string. Used by the tests.
    static Config from_json_string(const std::string& json);

    /// Serialise, so `argus --dump-config` shows the effective configuration
    /// including every default that was filled in.
    [[nodiscard]] std::string to_json_string(int indent = 2) const;

    void save(const std::string& path) const;

    /// Check for impossible or contradictory settings. Returns a list of
    /// problems; empty means the config is usable.
    ///
    /// Failing loudly at startup beats behaving strangely at 3 a.m.
    [[nodiscard]] std::vector<std::string> validate() const;
};

}  // namespace argus
