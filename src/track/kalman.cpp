#include "argus/track/kalman.hpp"

#include <algorithm>

namespace argus::track {

KalmanBoxFilter::KalmanBoxFilter(const BBox& initial, double process_noise,
                                 double measurement_noise)
    : process_noise_{process_noise} {
    x_ = cv::Mat::zeros(kStateDim, 1, CV_64F);
    const PixelPoint c = initial.center();
    x_.at<double>(0) = static_cast<double>(c.x);
    x_.at<double>(1) = static_cast<double>(c.y);
    x_.at<double>(2) = static_cast<double>(initial.w);
    x_.at<double>(3) = static_cast<double>(initial.h);
    // Velocities start at zero: on first sight we have no idea which way
    // somebody is going, and pretending otherwise would bias the first few
    // frames badly.

    I_ = cv::Mat::eye(kStateDim, kStateDim, CV_64F);
    F_ = cv::Mat::eye(kStateDim, kStateDim, CV_64F);

    // Measurement model: we observe the first four state components directly
    // (position and size) and none of the velocities.
    H_ = cv::Mat::zeros(kMeasureDim, kStateDim, CV_64F);
    for (int i = 0; i < kMeasureDim; ++i) {
        H_.at<double>(i, i) = 1.0;
    }

    R_ = cv::Mat::eye(kMeasureDim, kMeasureDim, CV_64F) * measurement_noise;

    // Initial covariance. Position is roughly where the detector says, so its
    // uncertainty is modest. Velocity is completely unknown, so we start it
    // large — that lets the first couple of observations move it freely instead
    // of the filter stubbornly insisting the target is stationary.
    P_ = cv::Mat::eye(kStateDim, kStateDim, CV_64F);
    for (int i = 0; i < 4; ++i) {
        P_.at<double>(i, i) = 10.0;
    }
    for (int i = 4; i < kStateDim; ++i) {
        P_.at<double>(i, i) = 1000.0;
    }

    Q_ = cv::Mat::eye(kStateDim, kStateDim, CV_64F) * process_noise;
}

BBox KalmanBoxFilter::predict(double dt) {
    // Guard against a zero or absurd dt — a stalled or reconnecting stream can
    // hand us either, and both make the covariance explode.
    dt = std::clamp(dt, 1e-3, 1.0);

    // Constant-velocity transition: position += velocity * dt.
    for (int i = 0; i < 4; ++i) {
        F_.at<double>(i, i + 4) = dt;
    }

    // Process noise scales with elapsed time: the longer we go without an
    // observation, the more the target could plausibly have deviated from a
    // straight line. Velocity terms get the larger share.
    for (int i = 0; i < 4; ++i) {
        Q_.at<double>(i, i)         = process_noise_ * dt;
        Q_.at<double>(i + 4, i + 4) = process_noise_ * dt * 10.0;
    }

    // The two prediction equations:
    //   x = F x          state moves forward under the motion model
    //   P = F P Fᵀ + Q   uncertainty grows
    x_ = F_ * x_;
    P_ = F_ * P_ * F_.t() + Q_;

    // Sizes cannot be negative. This can only happen if a bad measurement drove
    // the width velocity strongly negative; clamping is cheaper and safer than
    // letting a nonsense box propagate into the rules.
    x_.at<double>(2) = std::max(1.0, x_.at<double>(2));
    x_.at<double>(3) = std::max(1.0, x_.at<double>(3));

    return box();
}

void KalmanBoxFilter::update(const BBox& measurement) {
    cv::Mat z(kMeasureDim, 1, CV_64F);
    const PixelPoint c = measurement.center();
    z.at<double>(0) = static_cast<double>(c.x);
    z.at<double>(1) = static_cast<double>(c.y);
    z.at<double>(2) = static_cast<double>(measurement.w);
    z.at<double>(3) = static_cast<double>(measurement.h);

    // y = z - H x            the innovation: how wrong the prediction was
    const cv::Mat y = z - H_ * x_;

    // S = H P Hᵀ + R         innovation covariance: how surprised we should be
    const cv::Mat S = H_ * P_ * H_.t() + R_;

    // K = P Hᵀ S⁻¹           the Kalman gain: how much to trust the measurement
    //
    // S is 4x4 and symmetric positive-definite, so Cholesky is both faster and
    // numerically better behaved than a general inverse. If it ever fails
    // (which would mean S is not positive definite — a sign something upstream
    // is badly wrong) we skip the update rather than corrupt the state with
    // garbage.
    cv::Mat S_inv;
    if (!cv::invert(S, S_inv, cv::DECOMP_CHOLESKY)) {
        return;
    }

    const cv::Mat K = P_ * H_.t() * S_inv;

    // x = x + K y            correct the state
    x_ = x_ + K * y;

    // Joseph form: P = (I - K H) P (I - K H)ᵀ + K R Kᵀ
    //
    // The textbook shorthand P = (I - K H) P is algebraically equivalent but
    // loses symmetry to floating-point rounding over thousands of updates,
    // after which the filter slowly diverges. The Joseph form stays symmetric
    // and positive-definite by construction. It costs a few extra matrix
    // multiplies on 8x8 matrices — utterly irrelevant next to inference.
    const cv::Mat IKH = I_ - K * H_;
    P_ = IKH * P_ * IKH.t() + K * R_ * K.t();

    x_.at<double>(2) = std::max(1.0, x_.at<double>(2));
    x_.at<double>(3) = std::max(1.0, x_.at<double>(3));
}

BBox KalmanBoxFilter::box() const {
    const auto cx = static_cast<float>(x_.at<double>(0));
    const auto cy = static_cast<float>(x_.at<double>(1));
    const auto w  = static_cast<float>(x_.at<double>(2));
    const auto h  = static_cast<float>(x_.at<double>(3));
    return BBox{cx - w * 0.5F, cy - h * 0.5F, w, h};
}

cv::Point2d KalmanBoxFilter::velocity_px_s() const {
    return cv::Point2d{x_.at<double>(4), x_.at<double>(5)};
}

double KalmanBoxFilter::position_uncertainty() const {
    return P_.at<double>(0, 0) + P_.at<double>(1, 1);
}

}  // namespace argus::track
