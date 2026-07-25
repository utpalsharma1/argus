// ---------------------------------------------------------------------------
// argus/track/tracker.hpp
//
// Multi-object tracking: giving people a persistent identity across frames.
//
// Plain English: the detector has no memory. Every frame it reports "there are
// three people" with no idea whether they are the same three as last frame.
// Without identity you cannot measure anything that takes time — speed,
// duration, direction, "has been here eleven minutes" — and every interesting
// security event is a thing that takes time.
//
// So we hand out invisible name tags and keep them attached. Each frame:
//
//   1. PREDICT   — ask each existing track's Kalman filter where that person
//                  should be now, given where they were and how they were moving.
//   2. MATCH     — pair predictions with new detections optimally, using the
//                  Hungarian algorithm on a cost matrix built from box overlap.
//   3. UPDATE    — feed each matched detection into its track's filter.
//   4. BIRTH     — unmatched detections become new, tentative tracks.
//   5. DEATH     — tracks unmatched for too long are deleted.
//
// Two rules stop it being noisy in both directions:
//
//   * A new track stays TENTATIVE until it has been seen `min_hits` times in a
//     row. A single-frame false detection therefore never becomes a "person"
//     and never triggers a rule.
//   * A track survives `max_age_frames` without any match before deletion.
//     That is what lets someone walk behind a pillar and come out the other
//     side still holding the same identity — the filter keeps predicting
//     through the gap.
//
// This design is SORT (Simple Online Realtime Tracking). We use the optimal
// assignment step rather than the greedy shortcut, for the reason spelled out
// in assignment.hpp.
// ---------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"
#include "argus/geometry/ground_plane.hpp"
#include "argus/track/kalman.hpp"

namespace argus::track {

/// One moment in a track's life. The temporal rules read sequences of these.
struct Observation {
    TimePoint  at{};
    BBox       box{};
    PixelPoint feet{};                     ///< bottom-centre, where they touch the floor
    std::optional<GroundPoint> ground{};   ///< real-world position, if calibrated
    double     speed_mps{0.0};             ///< smoothed ground speed
    bool       has_pose{false};
    Pose       pose{};
};

enum class TrackState {
    Tentative,  ///< seen once or twice; not yet trusted or reported
    Confirmed,  ///< a real object
    Lost,       ///< unmatched recently; coasting on prediction
};

[[nodiscard]] const char* to_string(TrackState s) noexcept;

class Track {
public:
    Track(TrackId id, const Detection& det, TimePoint now, const TrackerConfig& cfg);

    void predict(double dt);
    void update(const Detection& det, TimePoint now,
                const geometry::GroundPlane& ground, double smoothing_alpha,
                double history_window_s);

    /// Called when no detection matched this frame.
    void mark_missed();

    void attach_pose(const Pose& pose);

    // --- Identity and state -------------------------------------------------
    [[nodiscard]] TrackId     id()    const noexcept { return id_; }
    [[nodiscard]] ObjectClass cls()   const noexcept { return cls_; }
    [[nodiscard]] TrackState  state() const noexcept { return state_; }
    [[nodiscard]] bool confirmed() const noexcept { return state_ == TrackState::Confirmed; }

    [[nodiscard]] int hits()              const noexcept { return hits_; }
    [[nodiscard]] int age_frames()        const noexcept { return age_; }
    [[nodiscard]] int time_since_update() const noexcept { return time_since_update_; }

    // --- Current estimate ---------------------------------------------------
    [[nodiscard]] BBox  box()   const { return kf_.box(); }
    [[nodiscard]] float score() const noexcept { return last_score_; }

    [[nodiscard]] PixelPoint feet() const { return kf_.box().feet(); }

    /// Latest real-world position, if the camera is calibrated.
    [[nodiscard]] std::optional<GroundPoint> ground() const;

    /// Smoothed ground speed in metres per second.
    [[nodiscard]] double speed_mps() const noexcept { return speed_mps_; }

    /// Seconds since this track was first seen.
    [[nodiscard]] double lifetime_s(TimePoint now) const {
        return ms_between(created_at_, now) / 1000.0;
    }

    [[nodiscard]] TimePoint created_at() const noexcept { return created_at_; }
    [[nodiscard]] TimePoint last_seen()  const noexcept { return last_seen_; }

    /// Ordered oldest-first. Trimmed to the configured window so memory stays
    /// bounded no matter how long somebody loiters.
    [[nodiscard]] const std::deque<Observation>& history() const noexcept {
        return history_;
    }

    [[nodiscard]] bool has_pose() const noexcept {
        return !history_.empty() && history_.back().has_pose;
    }
    [[nodiscard]] const Pose& pose() const noexcept { return history_.back().pose; }

private:
    TrackId     id_;
    ObjectClass cls_;
    TrackState  state_{TrackState::Tentative};

    KalmanBoxFilter kf_;

    int hits_{1};
    int age_{0};
    int time_since_update_{0};
    int min_hits_{3};

    float     last_score_{0.0F};
    TimePoint created_at_{};
    TimePoint last_seen_{};

    double speed_mps_{0.0};

    std::deque<Observation> history_;
};

// ---------------------------------------------------------------------------
// Tracker
// ---------------------------------------------------------------------------
class Tracker {
public:
    explicit Tracker(TrackerConfig cfg);

    /// Advance the tracker by one frame.
    ///
    /// @param dets  detections for this frame, already NMS-filtered
    /// @param now   capture time of the frame (steady clock)
    /// @param ground ground plane for this camera, used to convert positions
    ///               and speeds into metres
    /// @param rules  supplies the velocity smoothing factor and history window
    void update(const std::vector<Detection>& dets, TimePoint now,
                const geometry::GroundPlane& ground, const RulesConfig& rules);

    /// Attach poses to whichever tracks they overlap. Pose estimation runs
    /// independently of detection, so its people must be matched back onto
    /// existing identities — by box overlap, using the same optimal assignment.
    void attach_poses(const std::vector<BBox>& pose_boxes,
                      const std::vector<Pose>& poses);

    /// All live tracks, including tentative ones.
    [[nodiscard]] const std::vector<Track>& tracks() const noexcept { return tracks_; }

    /// Only tracks that have passed the confirmation threshold. This is what
    /// the rules engine consumes.
    [[nodiscard]] std::vector<const Track*> confirmed() const;

    [[nodiscard]] std::size_t confirmed_count() const;

    /// Distance in metres between the two closest confirmed people, or a large
    /// value if fewer than two are present. Used to decide whether the pose
    /// stage is worth running.
    [[nodiscard]] double closest_pair_distance_m() const;

    void reset();

    [[nodiscard]] std::uint64_t total_created() const noexcept { return next_id_ - 1; }

private:
    TrackerConfig      cfg_;
    std::vector<Track> tracks_;
    TrackId            next_id_{1};
    TimePoint          last_update_{};
    bool               have_last_update_{false};
};

}  // namespace argus::track
