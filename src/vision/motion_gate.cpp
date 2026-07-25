#include "argus/vision/motion_gate.hpp"

#include <opencv2/imgproc.hpp>

#include "argus/core/metrics.hpp"

namespace argus::vision {

MotionGate::MotionGate(MotionGateConfig cfg) : cfg_{std::move(cfg)} {}

void MotionGate::reset() {
    initialised_ = false;
    background_.release();
}

MotionGate::Result MotionGate::check(const Frame& frame) {
    Result result;
    ++checked_;

    if (!cfg_.enabled || !frame.valid()) {
        ++passed_;
        return result;  // gate disabled: everything passes
    }

    metrics::ScopedTimer timer{metrics::histogram("vision.motion_gate")};

    // Shrink hard. We only need to know *whether* something moved, not what it
    // was, so 160x90 is plenty — and it makes every subsequent operation
    // roughly 60x cheaper than working at 720p. INTER_AREA is the correct
    // interpolation for downscaling: it averages the pixels being merged rather
    // than sampling one of them, which suppresses aliasing that would otherwise
    // read as false motion.
    cv::resize(frame.bgr, small_, cv::Size{cfg_.width, cfg_.height}, 0, 0,
               cv::INTER_AREA);
    cv::cvtColor(small_, gray_, cv::COLOR_BGR2GRAY);

    // A light blur removes sensor noise, which at night can otherwise flicker
    // enough pixels to look like a person.
    cv::GaussianBlur(gray_, gray_, cv::Size{5, 5}, 0);

    gray_.convertTo(gray32_, CV_32F);

    if (!initialised_) {
        gray32_.copyTo(background_);
        initialised_ = true;
        last_forced_ = frame.captured_at;
        ++passed_;
        result.forced = true;
        return result;  // first frame: nothing to compare against
    }

    // |current - background|
    cv::absdiff(gray32_, background_, diff_);

    // Update the background model *before* deciding, using a low learning rate.
    // accumulateWeighted computes: background = (1-a)*background + a*current.
    //
    // The learning rate is a genuine trade-off. Fast adaptation copes with
    // changing daylight and headlights sweeping a wall, but it also absorbs a
    // person who has stopped moving, making them vanish. We bias slow and rely
    // on the forced interval to catch the stationary case.
    cv::accumulateWeighted(gray32_, background_, cfg_.background_learning_rate);

    cv::threshold(diff_, mask_, static_cast<double>(cfg_.pixel_threshold), 255,
                  cv::THRESH_BINARY);
    mask_.convertTo(mask_, CV_8U);

    // Erode then dilate (an "opening"): erosion deletes isolated speckles,
    // dilation restores the size of whatever survived. This removes noise
    // without shrinking real moving objects.
    static const cv::Mat kernel =
        cv::getStructuringElement(cv::MORPH_RECT, cv::Size{3, 3});
    cv::morphologyEx(mask_, mask_, cv::MORPH_OPEN, kernel);

    const int    changed  = cv::countNonZero(mask_);
    const double total    = static_cast<double>(cfg_.width * cfg_.height);
    result.motion_fraction = static_cast<double>(changed) / total;

    // The periodic override. Someone standing perfectly still generates no
    // motion at all, and would be invisible forever without this.
    const double since_forced_s =
        ms_between(last_forced_, frame.captured_at) / 1000.0;
    const bool force_now = since_forced_s >= cfg_.forced_interval_s;

    const bool motion_detected = result.motion_fraction >= cfg_.min_area_fraction;

    result.should_run_detector = motion_detected || force_now;
    result.forced              = force_now && !motion_detected;

    if (force_now) {
        last_forced_ = frame.captured_at;
    }

    // Report where the movement was, scaled back up to full frame coordinates.
    // Later stages can use this to crop, though we currently only log it.
    if (motion_detected) {
        const cv::Rect r = cv::boundingRect(mask_);
        const double sx  = static_cast<double>(frame.width())  / cfg_.width;
        const double sy  = static_cast<double>(frame.height()) / cfg_.height;
        result.motion_bbox = cv::Rect{
            static_cast<int>(r.x * sx), static_cast<int>(r.y * sy),
            static_cast<int>(r.width * sx), static_cast<int>(r.height * sy)};
    }

    if (result.should_run_detector) {
        ++passed_;
        metrics::counter("vision.motion_gate.passed").inc();
    } else {
        metrics::counter("vision.motion_gate.skipped").inc();
    }

    return result;
}

}  // namespace argus::vision
