// ---------------------------------------------------------------------------
// argus/temporal/kinematics.hpp
//
// Physical measurements extracted from a track's recent history.
//
// Plain English: this file answers questions about how a person has been
// moving. How fast? Did they suddenly drop? Have they stayed in one small area?
// Are their arms thrashing? Is somebody closing on them?
//
// Every function here returns a number with a real unit — metres, metres per
// second, seconds, degrees — never a pixel and never a unitless score. That is
// what makes the rules that consume them defensible in a sentence, and what
// makes them transfer between cameras unchanged.
//
// These are deliberately small, pure functions with no state. That means they
// can be unit-tested against synthetic tracks with known answers: build a track
// that moves at exactly 4 m/s, assert the function says 4. You cannot do that
// with a neural network.
// ---------------------------------------------------------------------------
#pragma once

#include <optional>
#include <vector>

#include "argus/core/types.hpp"
#include "argus/track/tracker.hpp"

namespace argus::temporal {

using track::Track;

// ---------------------------------------------------------------------------
// Speed and displacement
// ---------------------------------------------------------------------------

/// Average ground speed over the last `window_s` seconds, in m/s.
/// nullopt when there is not enough calibrated history to answer honestly.
[[nodiscard]] std::optional<double> mean_speed_mps(const Track& t, double window_s);

/// True if the track's speed has stayed above `threshold_mps` continuously for
/// at least `sustain_s` seconds.
///
/// The sustain requirement is what separates "running" from "one noisy frame".
/// Without it, a single bad detection produces an instantaneous 8 m/s reading
/// and the running rule fires on a stationary person.
[[nodiscard]] bool sustained_speed_above(const Track& t, double threshold_mps,
                                         double sustain_s);

/// Radius of the smallest circle containing every position in the last
/// `window_s` seconds, in metres. Small radius over a long window = loitering.
[[nodiscard]] std::optional<double> containment_radius_m(const Track& t,
                                                         double window_s);

/// Straight-line distance between where the track was `window_s` ago and where
/// it is now. Distinguishes "walked 50 m down the corridor" from "paced back
/// and forth over 50 m of walking but went nowhere".
[[nodiscard]] std::optional<double> net_displacement_m(const Track& t,
                                                       double window_s);

// ---------------------------------------------------------------------------
// Interaction between two people
// ---------------------------------------------------------------------------

struct ApproachInfo {
    double current_distance_m{0.0};
    double closing_speed_mps{0.0};   ///< positive = getting closer
    double distance_closed_m{0.0};   ///< how much the gap has shrunk in the window
    bool   valid{false};
};

/// Measure how two tracks are converging (or not) over `window_s`.
[[nodiscard]] ApproachInfo approach_between(const Track& a, const Track& b,
                                            double window_s);

// ---------------------------------------------------------------------------
// Group convergence
// ---------------------------------------------------------------------------

struct ConvergenceInfo {
    int    people{0};
    double spread_now_m{0.0};        ///< mean distance from the group's centre
    double spread_before_m{0.0};     ///< the same, `window_s` ago
    double shrink_m{0.0};            ///< positive = the group is tightening
    double mean_inward_speed_mps{0.0};
    bool   valid{false};
};

/// Is this group COMING TOGETHER, or merely standing near each other?
///
/// That distinction is the whole point, and getting it wrong made the original
/// crowding rule useless. Counting how many people are within a radius measures
/// DENSITY, and density is normal — nine people near each other on a walkway at
/// 5 p.m. is a Tuesday. It fired constantly on ordinary busy scenes.
///
/// What matters is CONVERGENCE: several people closing on the same point at
/// once. That is a fight forming, or people surrounding somebody. A queue, a
/// bus stop and a packed corridor are all dense, and none of them are
/// converging.
///
/// Measured as the group's mean distance from its own centre, now versus
/// `window_s` ago. Shrinking means closing in.
[[nodiscard]] ConvergenceInfo detect_convergence(
    const std::vector<const Track*>& group, double window_s);

// ---------------------------------------------------------------------------
// Falls
// ---------------------------------------------------------------------------

struct FallEvidence {
    double vertical_drop_m{0.0};      ///< how far the body centre fell
    double drop_duration_s{0.0};      ///< over what interval
    double aspect_ratio_change{0.0};  ///< tall-and-thin -> short-and-wide
    double stillness_s{0.0};          ///< how long they have been motionless since
    double torso_angle_deg{-1.0};     ///< from pose; 90 = upright, 0 = horizontal
    bool   valid{false};

    /// 0..1 confidence combining the above.
    [[nodiscard]] double confidence(double required_drop_m,
                                    double required_stillness_s) const;
};

/// Look for the signature of a fall in a track's recent history.
///
/// The signature has three parts, and requiring all three is what stops it
/// firing on people sitting down, crouching to tie a shoelace, or bending to
/// pick something up:
///
///   1. A rapid vertical drop — fast, because sitting down is slow.
///   2. The bounding box changing from tall-and-thin to short-and-wide, which
///      is what a body going horizontal looks like from any camera angle.
///   3. Stillness afterwards — people who crouch get back up; people who fall
///      and are hurt do not.
[[nodiscard]] FallEvidence detect_fall(const Track& t, double window_s,
                                       double stillness_speed_mps);

// ---------------------------------------------------------------------------
// Erratic motion (struggling, flailing, striking)
// ---------------------------------------------------------------------------

struct ErraticEvidence {
    double max_limb_speed_mps{0.0};
    int    direction_reversals{0};    ///< back-and-forth changes in the window
    double mean_limb_speed_mps{0.0};
    bool   valid{false};
};

/// Analyse wrist and ankle motion from the pose history.
///
/// A wave is one smooth arc. A struggle is repeated fast reversals. Counting
/// direction changes separates them, which a raw speed threshold cannot.
[[nodiscard]] ErraticEvidence detect_erratic_motion(const Track& t,
                                                    double window_s);

// ---------------------------------------------------------------------------
// Pose-derived geometry
// ---------------------------------------------------------------------------

/// Angle of the torso (shoulder midpoint to hip midpoint) from horizontal, in
/// degrees. 90 = standing upright, 0 = lying flat.
/// nullopt when the relevant keypoints are not confidently visible.
[[nodiscard]] std::optional<double> torso_angle_deg(const Pose& pose,
                                                    float min_keypoint_score);

/// Is this pose plausible enough to reason about? Rejects skeletons where the
/// model has essentially guessed.
[[nodiscard]] bool pose_is_reliable(const Pose& pose, float min_keypoint_score);

}  // namespace argus::temporal
