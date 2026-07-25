#include "argus/geometry/ground_plane.hpp"

#include <cmath>
#include <sstream>

#include <opencv2/calib3d.hpp>

#include "argus/core/log.hpp"

namespace argus::geometry {
namespace {

constexpr const char* kMod = "geometry";

/// Below this, the homogeneous divisor is effectively zero and the point maps
/// to infinity — the horizon. Dividing by it produces a huge, confident,
/// completely wrong answer, which is worse than admitting we do not know.
constexpr double kMinHomogeneousW = 1e-7;

constexpr double kPi = 3.14159265358979323846;

}  // namespace

GroundPlane::GroundPlane(GroundPlaneConfig cfg) : cfg_{std::move(cfg)} {
    if (cfg_.enabled && cfg_.correspondences.size() >= 4) {
        calibrate(cfg_.correspondences);
    }
}

bool GroundPlane::calibrate(const std::vector<GroundPointPair>& points) {
    calibrated_  = false;
    rms_error_m_ = 0.0;

    if (points.size() < 4) {
        LOG_WARN(kMod, "need at least 4 correspondences, got " << points.size());
        return false;
    }

    std::vector<cv::Point2f> src;  // image, pixels
    std::vector<cv::Point2f> dst;  // world, metres
    src.reserve(points.size());
    dst.reserve(points.size());

    for (const auto& p : points) {
        src.emplace_back(p.image.x, p.image.y);
        dst.emplace_back(static_cast<float>(p.world.x), static_cast<float>(p.world.y));
    }

    // With exactly 4 points the homography is exactly determined and any method
    // gives the same answer. With more, RANSAC discards outliers — which is
    // valuable, because a human clicking points on a video frame will
    // occasionally click something that is not on the floor.
    cv::Mat H;
    if (points.size() == 4) {
        H = cv::findHomography(src, dst, 0);
    } else {
        H = cv::findHomography(src, dst, cv::RANSAC, 0.5);
    }

    if (H.empty()) {
        LOG_ERROR(kMod, "homography computation failed — are the four points "
                        "collinear or nearly so?");
        return false;
    }

    H.convertTo(H_, CV_64F);

    // Normalise the sign of H.
    //
    // A homography is only defined up to scale, so H and -H describe the same
    // mapping — but the SIGN of the homogeneous divisor w tells us which side
    // of the camera a point is on. cv::findHomography may return either sign,
    // so we pin it: evaluate w at the centroid of the calibration points (which
    // are on the floor in front of the camera by construction) and flip H if
    // that comes out negative.
    //
    // Without this, points beyond the horizon produce a negative w, the
    // division flips them back into the valid range, and to_ground() returns a
    // confident, plausible-looking, completely wrong position.
    {
        double cx = 0.0;
        double cy = 0.0;
        for (const auto& p : points) {
            cx += static_cast<double>(p.image.x);
            cy += static_cast<double>(p.image.y);
        }
        cx /= static_cast<double>(points.size());
        cy /= static_cast<double>(points.size());

        const double* h = H_.ptr<double>();
        const double w_centre = h[6] * cx + h[7] * cy + h[8];
        if (w_centre < 0.0) {
            H_ = -H_;
        }
    }

    if (!cv::invert(H_, H_inv_, cv::DECOMP_LU)) {
        LOG_ERROR(kMod, "homography is singular and cannot be inverted");
        return false;
    }

    calibrated_ = true;

    // Measure how well the fit reproduces the points it was given. Reporting
    // this is what makes the calibration honest: an installer can see whether
    // their clicks were good before trusting any speed the system reports.
    double sum_sq = 0.0;
    for (const auto& p : points) {
        const auto mapped = to_ground(p.image);
        if (!mapped) {
            continue;
        }
        const double dx = mapped->x - p.world.x;
        const double dy = mapped->y - p.world.y;
        sum_sq += dx * dx + dy * dy;
    }
    rms_error_m_ = std::sqrt(sum_sq / static_cast<double>(points.size()));

    LOG_INFO(kMod, "calibrated with " << points.size()
                                      << " points, RMS reprojection error "
                                      << rms_error_m_ << " m");

    if (rms_error_m_ > 0.5) {
        LOG_WARN(kMod, "reprojection error is high (" << rms_error_m_
                       << " m). Check that every clicked point is actually on "
                          "the floor and that the stated distances are correct.");
    }

    return true;
}

std::optional<GroundPoint> GroundPlane::to_ground(PixelPoint p) const {
    if (!calibrated_) {
        return std::nullopt;
    }

    // Homogeneous coordinates: append a 1, multiply by H, divide through by the
    // resulting third component. The division is what encodes perspective.
    const double x = static_cast<double>(p.x);
    const double y = static_cast<double>(p.y);

    const double* h = H_.ptr<double>();
    const double wx = h[0] * x + h[1] * y + h[2];
    const double wy = h[3] * x + h[4] * y + h[5];
    const double w  = h[6] * x + h[7] * y + h[8];

    // Two rejections in one test, and the sign half matters more than it looks.
    //
    //   w near zero  -> the point maps towards infinity: it is on the horizon
    //                   line, and any answer is numerical noise.
    //   w negative   -> the point is BEYOND the horizon, i.e. geometrically
    //                   behind the camera plane. Dividing by a negative w
    //                   silently folds it back into the valid range and yields
    //                   a confident, plausible, wrong position.
    //
    // calibrate() pins the sign of H so that points in front of the camera have
    // w > 0, which is what makes this test meaningful.
    if (w < kMinHomogeneousW) {
        return std::nullopt;
    }

    GroundPoint g{wx / w, wy / w};

    if (!std::isfinite(g.x) || !std::isfinite(g.y)) {
        return std::nullopt;
    }

    // Guard the far field. Near the horizon a single pixel of detector jitter
    // maps to tens of metres, so a "person" there would appear to teleport.
    const double dist = std::sqrt(g.x * g.x + g.y * g.y);
    if (dist > cfg_.max_valid_distance_m) {
        return std::nullopt;
    }

    return g;
}

std::optional<PixelPoint> GroundPlane::to_image(GroundPoint g) const {
    if (!calibrated_) {
        return std::nullopt;
    }

    const double* h = H_inv_.ptr<double>();
    const double px = h[0] * g.x + h[1] * g.y + h[2];
    const double py = h[3] * g.x + h[4] * g.y + h[5];
    const double w  = h[6] * g.x + h[7] * g.y + h[8];

    if (std::abs(w) < kMinHomogeneousW) {
        return std::nullopt;
    }

    return PixelPoint{static_cast<float>(px / w), static_cast<float>(py / w)};
}

std::optional<double> GroundPlane::distance_m(PixelPoint a, PixelPoint b) const {
    const auto ga = to_ground(a);
    const auto gb = to_ground(b);
    if (!ga || !gb) {
        return std::nullopt;
    }
    return ga->distance_to(*gb);
}

void GroundPlane::set_image_size(int width, int height) {
    if (width <= 0 || height <= 0) {
        return;
    }
    image_width_  = width;
    image_height_ = height;

    // Assume a 70-degree horizontal field of view. That is typical for fixed
    // CCTV: wide enough to cover a corridor, not so wide that it is a fisheye.
    //
    //     focal_px = (width / 2) / tan(hfov / 2)
    //
    // This is a guess, and it is the largest single source of error in the
    // uncalibrated path. It is also why the honest answer to "how accurate are
    // these distances?" is "calibrate the camera".
    constexpr double kAssumedHfovDeg = 70.0;
    const double half_fov_rad = (kAssumedHfovDeg * 0.5) * kPi / 180.0;
    focal_px_ = (static_cast<double>(width) * 0.5) / std::tan(half_fov_rad);

    if (!calibrated_) {
        LOG_INFO(kMod, "uncalibrated fallback active: " << width << "x" << height
                       << ", assumed " << kAssumedHfovDeg << " deg HFOV -> focal "
                       << focal_px_ << " px");
    }
}

std::optional<GroundPoint> GroundPlane::estimate_ground(
    PixelPoint feet, float box_height_px) const {
    if (focal_px_ <= 0.0 || box_height_px <= 4.0F) {
        return std::nullopt;
    }

    // Similar triangles. A person of known real height H spanning h pixels sits
    // at distance:  depth = focal_px * H / h
    //
    // The taller they appear, the nearer they are — the same cue your own eyes
    // use, and the reason a photograph of a road looks like it narrows.
    const double depth_m =
        focal_px_ * cfg_.assumed_person_height_m / static_cast<double>(box_height_px);

    if (!std::isfinite(depth_m) || depth_m <= 0.1 ||
        depth_m > cfg_.max_valid_distance_m) {
        return std::nullopt;
    }

    // Horizontal offset from the optical axis, scaled by depth. A person the
    // same number of pixels off-centre is physically further off-centre the
    // further away they are.
    const double dx_px    = static_cast<double>(feet.x) -
                            static_cast<double>(image_width_) * 0.5;
    const double lateral_m = dx_px * depth_m / focal_px_;

    // x = left/right across the scene, y = away from the camera. Same
    // convention the homography path uses, so downstream code is identical.
    return GroundPoint{lateral_m, depth_m};
}

std::optional<GroundPoint> GroundPlane::to_ground_best(
    PixelPoint feet, float box_height_px) const {
    if (calibrated_) {
        if (const auto exact = to_ground(feet)) {
            return exact;
        }
        // Calibrated but this particular point is past the horizon or too far.
        // Fall through rather than return nothing — a rough answer beats a
        // silently dead rule.
    }
    return estimate_ground(feet, box_height_px);
}

double GroundPlane::metres_per_pixel_from_height(float box_height_px) const {
    if (box_height_px <= 1.0F) {
        return 0.0;
    }
    // If a 1.70 m person occupies 200 pixels of height, then one pixel spans
    // 1.70 / 200 = 0.0085 m. Assumes the person is upright and average — which
    // is wrong for someone lying down, and that is precisely why this is the
    // fallback rather than the method.
    return cfg_.assumed_person_height_m / static_cast<double>(box_height_px);
}

double GroundPlane::pixel_speed_to_mps(PixelPoint at, double speed_px_s,
                                       float box_height_px) const {
    if (calibrated_) {
        // Convert by measuring how far one pixel actually spans at this
        // location, by mapping the point and a neighbour one pixel away.
        // Doing it locally rather than with a global scale factor is the whole
        // point: the scale genuinely differs across the image.
        const auto here  = to_ground(at);
        const auto there = to_ground(PixelPoint{at.x + 1.0F, at.y});
        const auto below = to_ground(PixelPoint{at.x, at.y + 1.0F});

        if (here && there && below) {
            const double m_per_px_x = here->distance_to(*there);
            const double m_per_px_y = here->distance_to(*below);
            // Average the two axes. They differ under perspective — vertical
            // image movement covers more ground than horizontal, because the
            // camera is tilted.
            const double m_per_px = (m_per_px_x + m_per_px_y) * 0.5;
            return speed_px_s * m_per_px;
        }
    }

    return speed_px_s * metres_per_pixel_from_height(box_height_px);
}

std::string GroundPlane::describe() const {
    std::ostringstream oss;
    if (calibrated_) {
        oss << "calibrated (" << cfg_.correspondences.size()
            << " points, RMS " << rms_error_m_ << " m)";
    } else {
        oss << "uncalibrated — falling back to height-based scale (assumes "
            << cfg_.assumed_person_height_m << " m people)";
    }
    return oss.str();
}

}  // namespace argus::geometry
