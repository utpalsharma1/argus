// ---------------------------------------------------------------------------
// argus/geometry/ground_plane.hpp
//
// Turning pixels into metres. The single most important idea in Argus.
//
// THE PROBLEM, in plain English:
//
// A camera looks at the floor at an angle, so distance in the picture has
// nothing to do with distance in the world. Someone near the camera fills half
// the frame; the same person at the far end is forty pixels tall. "Moved 50
// pixels" therefore means completely different things in different parts of the
// same image — a shuffle at the bottom of frame, a sprint at the top.
//
// This is why cheap analytics systems are so bad. Their thresholds are in
// pixels, so every camera has to be hand-tuned by an installer, and the tuning
// is only valid for that exact lens at that exact mounting height. Move the
// camera and it all breaks.
//
// THE SOLUTION:
//
// Do what your brain does automatically. You know a photograph of a road shows
// a straight road of constant width even though the road appears to narrow —
// because you understand the viewing angle and mentally flatten it into a plan
// view. We do the same thing arithmetically.
//
// Mark four points on the floor in the image and say where they really are —
// "these four are the corners of a 3x4 metre patch". From those four
// correspondences we can compute a 3x3 matrix that maps ANY floor point in the
// image to its real position, in metres, on a top-down map.
//
// Technical name: a homography, or planar perspective transform. It is exact
// (not an approximation) for points lying on a single flat plane, which is
// precisely what a floor is.
//
// WHAT IT BUYS:
//
//   Before:  "the box moved 47 pixels between frames"       (meaningless)
//   After:   "that person is moving at 4.1 metres/second"   (that is running)
//
// Thresholds become facts about human beings rather than facts about one
// camera. "Running is above 3 m/s" is true on every camera in the world. Point
// Argus at a new camera, click four spots on the floor, done — no retuning.
//
// TWO LIMITATIONS, stated honestly because interviewers will ask:
//
//   1. It only works for points ON the plane. That is why we use the feet
//      point: feet touch the floor, torsos float above it.
//   2. Accuracy degrades towards the horizon, where a one-pixel error maps to
//      an enormous ground distance. We detect and reject that region rather
//      than reporting a confident wrong number.
// ---------------------------------------------------------------------------
#pragma once

#include <optional>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::geometry {

class GroundPlane {
public:
    /// Build from a config block. If calibration is disabled or the
    /// correspondences are unusable, the object still works but falls back to
    /// height-based scale estimation — degraded, never broken.
    explicit GroundPlane(GroundPlaneConfig cfg);

    /// True when a proper homography was computed.
    [[nodiscard]] bool calibrated() const noexcept { return calibrated_; }

    /// Map an image point on the floor to real-world metres.
    /// Returns nullopt when the point is above the horizon, behind the camera,
    /// or implausibly far — cases where the maths is numerically meaningless.
    [[nodiscard]] std::optional<GroundPoint> to_ground(PixelPoint p) const;

    /// The inverse: where a real-world position appears in the image. Used to
    /// draw the calibration grid overlay.
    [[nodiscard]] std::optional<PixelPoint> to_image(GroundPoint g) const;

    /// Real-world distance in metres between two image points on the floor.
    [[nodiscard]] std::optional<double> distance_m(PixelPoint a, PixelPoint b) const;

    /// Fallback scale when uncalibrated: metres per pixel, estimated from how
    /// tall a person's bounding box is versus how tall people actually are.
    ///
    /// Crude — it assumes the person is standing upright and of average height —
    /// but it degrades gracefully instead of failing, and it means Argus does
    /// something sensible out of the box before anyone calibrates anything.
    [[nodiscard]] double metres_per_pixel_from_height(float box_height_px) const;

    /// Convert a pixel velocity to metres per second at a given image location.
    /// Uses the homography where available and the height fallback otherwise.
    [[nodiscard]] double pixel_speed_to_mps(PixelPoint at, double speed_px_s,
                                            float box_height_px) const;

    /// Tell the fallback estimator how big the frames are. Called by the stream
    /// worker once the video dimensions are known.
    void set_image_size(int width, int height);

    /// Position estimate WITHOUT a homography, from a person's bounding box.
    ///
    /// A pinhole camera model with two assumptions: people are
    /// `assumed_person_height_m` tall, and the lens has a typical CCTV field of
    /// view. A person's height in pixels then gives their distance:
    ///
    ///     depth_m = focal_px * real_height_m / box_height_px
    ///
    /// and the horizontal offset follows from where they sit in frame.
    ///
    /// THIS EXISTS BECAUSE THE ALTERNATIVE WAS SILENT FAILURE. Without it,
    /// `to_ground()` returns nothing on an uncalibrated camera, so every rule
    /// that compares two people's positions — rapid approach, tailgating,
    /// crowding, loitering — never fires. Not "fires less accurately": never
    /// fires, with no error anywhere. The system looks like it is working.
    ///
    /// Absolute accuracy is poor: a tall person reads as nearer than they are,
    /// a crouching one as much further. But the pairwise rules care about
    /// distances *changing*, and the bias is roughly constant per person, so
    /// relative measurements survive far better than absolute ones.
    ///
    /// Always prefer a real calibration. See ADR-0009.
    [[nodiscard]] std::optional<GroundPoint> estimate_ground(
        PixelPoint feet, float box_height_px) const;

    /// Homography when calibrated, pinhole estimate otherwise. This is what the
    /// tracker calls — it should not have to know which is in use.
    [[nodiscard]] std::optional<GroundPoint> to_ground_best(
        PixelPoint feet, float box_height_px) const;

    /// Root-mean-square reprojection error over the calibration points, in
    /// metres. This is the honest quality measure for a calibration: it says
    /// how far the fitted homography misses the points it was given.
    ///
    /// Under ~0.15 m is good. Over ~0.5 m usually means a clicked point was not
    /// actually on the floor, or the stated real-world distances were wrong.
    [[nodiscard]] double reprojection_error_m() const noexcept { return rms_error_m_; }

    /// Human-readable calibration summary for the startup banner.
    [[nodiscard]] std::string describe() const;

    /// Recompute from a fresh set of correspondences. Used by the interactive
    /// calibration tool as the user clicks.
    bool calibrate(const std::vector<GroundPointPair>& points);

private:
    GroundPlaneConfig cfg_;

    cv::Mat H_;      ///< 3x3 image -> ground
    cv::Mat H_inv_;  ///< 3x3 ground -> image

    bool   calibrated_{false};
    double rms_error_m_{0.0};

    // Frame geometry, used only by the uncalibrated fallback.
    int    image_width_{0};
    int    image_height_{0};
    double focal_px_{0.0};   ///< derived from an assumed field of view
};

}  // namespace argus::geometry
