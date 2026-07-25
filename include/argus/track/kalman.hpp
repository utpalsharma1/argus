// ---------------------------------------------------------------------------
// argus/track/kalman.hpp
//
// A Kalman filter for a moving bounding box.
//
// Plain English: the detector's boxes wobble. Even a person standing perfectly
// still gets a box that jitters a few pixels every frame, because the network
// is making a fresh guess each time with no memory of the last one. If you
// compute speed by differencing raw box positions, that jitter becomes fake
// velocity — and at a distance, a few pixels of wobble can read as several
// metres per second.
//
// A Kalman filter fixes this by holding two beliefs at once:
//
//   1. A model of how things move. People travel roughly in straight lines at
//      roughly constant speed over short intervals. So from the last known
//      position and velocity we can PREDICT where someone should be now.
//   2. A fresh measurement, which is noisy but independent.
//
// It then blends the two, weighted by how much it trusts each. Trust the
// prediction more and the output is smooth but slow to react; trust the
// measurement more and it is responsive but jittery. The filter computes that
// balance optimally rather than by a hand-tuned constant.
//
// Two extra benefits that matter as much as the smoothing:
//   * Velocity comes out directly as part of the state, rather than being
//     differenced out of positions. That is exactly what the temporal rules
//     need.
//   * When a person is briefly hidden behind a pillar, the filter keeps
//     predicting where they must be. Identity survives the occlusion.
//
// STATE   [cx, cy, w, h, vx, vy, vw, vh]  — centre, size, and their velocities
// MEASURE [cx, cy, w, h]                  — what the detector reports
// ---------------------------------------------------------------------------
#pragma once

#include <opencv2/core.hpp>

#include "argus/core/types.hpp"

namespace argus::track {

class KalmanBoxFilter {
public:
    /// @param initial            first observed box, used to seed the state
    /// @param process_noise      how much we expect real motion to deviate from
    ///                           constant velocity. Higher = trust the model
    ///                           less, react faster, smooth less.
    /// @param measurement_noise  how much we distrust the detector's box.
    ///                           Higher = smooth more, lag more.
    KalmanBoxFilter(const BBox& initial, double process_noise,
                    double measurement_noise);

    /// Advance the state by `dt` seconds without a new observation.
    /// Called once per frame, before matching. Returns the predicted box.
    BBox predict(double dt);

    /// Fold in an observed box.
    void update(const BBox& measurement);

    /// Current best estimate of the box.
    [[nodiscard]] BBox box() const;

    /// Current velocity of the box centre, in pixels per second.
    /// The ground-plane layer converts this to metres per second.
    [[nodiscard]] cv::Point2d velocity_px_s() const;

    /// Trace of the position covariance — how uncertain we currently are.
    /// Grows while a track coasts unobserved, which is a useful signal for
    /// deciding when to give up on it.
    [[nodiscard]] double position_uncertainty() const;

private:
    static constexpr int kStateDim   = 8;
    static constexpr int kMeasureDim = 4;

    cv::Mat x_;  ///< state estimate,        8x1
    cv::Mat P_;  ///< estimate covariance,   8x8
    cv::Mat F_;  ///< state transition,      8x8
    cv::Mat H_;  ///< measurement model,     4x8
    cv::Mat Q_;  ///< process noise,         8x8
    cv::Mat R_;  ///< measurement noise,     4x4
    cv::Mat I_;  ///< identity,              8x8

    double process_noise_{1.0};
};

}  // namespace argus::track
