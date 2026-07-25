// ---------------------------------------------------------------------------
// argus/vision/pose_estimator.hpp
//
// Rung three of the cascade, and the most expensive: "what are these people's
// bodies actually doing?"
//
// Plain English: the detector gives you a rectangle around a person. A
// rectangle cannot tell a fall from a crouch, or a punch from a wave — both
// look like "a person, roughly here". Pose estimation finds seventeen specific
// landmarks on the body: eyes, shoulders, elbows, wrists, hips, knees, ankles.
//
// With those you can measure real things. Wrist moving at 4 m/s in a repeated
// back-and-forth pattern is a strike, not a greeting. Head dropping 1.5 m in
// under half a second, then not moving, is a fall and not sitting down. Torso
// horizontal instead of vertical means somebody is on the ground.
//
// This is the stage that only runs when the situation warrants it — typically
// under 1% of frames. If it ran on every frame we would manage two cameras.
// ---------------------------------------------------------------------------
#pragma once

#include <memory>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::vision {

/// A detected person together with their skeleton.
struct PosedPerson {
    BBox  box{};
    float score{0.0F};
    Pose  pose{};
};

class PoseEstimator {
public:
    PoseEstimator(PoseConfig cfg, int intra_threads);
    ~PoseEstimator();

    PoseEstimator(const PoseEstimator&)            = delete;
    PoseEstimator& operator=(const PoseEstimator&) = delete;
    PoseEstimator(PoseEstimator&&) noexcept;
    PoseEstimator& operator=(PoseEstimator&&) noexcept;

    /// Estimate poses for every person in the frame. Keypoints come back in the
    /// frame's own pixel coordinates.
    [[nodiscard]] std::vector<PosedPerson> estimate(const cv::Mat& bgr);

    /// Should pose estimation run at all for this frame?
    ///
    /// Kept as a static helper rather than buried inside estimate() so that the
    /// gating policy is visible and testable on its own — it is a policy
    /// decision about spending CPU, not an implementation detail.
    [[nodiscard]] static bool should_run(const PoseConfig&             cfg,
                                         const std::vector<Detection>& dets,
                                         double closest_pair_distance_m);

    [[nodiscard]] std::string describe() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace argus::vision
