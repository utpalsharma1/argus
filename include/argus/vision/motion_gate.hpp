// ---------------------------------------------------------------------------
// argus/vision/motion_gate.hpp
//
// Rung one of the cascade: the cheapest possible question, asked first.
//
// Plain English: before spending 35 milliseconds asking a neural network "is
// there a person here?", spend 0.2 milliseconds asking "did anything in this
// picture change at all?" A corridor at 3 a.m. is identical frame after frame,
// and there is no point running an AI model on a photograph of an empty
// corridor 12 times a second, forever.
//
// This is the single decision that makes 8 cameras fit on a 15 W laptop. Real
// CCTV footage is boring upwards of 90% of the time, so the expensive stages
// almost never run.
//
// How it works: keep a slowly-updating "average picture" of the scene — the
// background. Compare each new frame against it. Pixels that differ a lot are
// moving. If enough pixels moved, wake the detector.
//
// Technical name: running-average background subtraction.
//
// Two deliberate safety valves:
//   * The forced interval. Even with zero motion we run the detector every few
//     seconds anyway, in case someone is standing perfectly still.
//   * A slow learning rate. If the background adapted quickly, a person who
//     stopped moving would be absorbed into it and become invisible.
// ---------------------------------------------------------------------------
#pragma once

#include <opencv2/core.hpp>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::vision {

class MotionGate {
public:
    explicit MotionGate(MotionGateConfig cfg);

    struct Result {
        bool   should_run_detector{true};
        double motion_fraction{0.0};   ///< share of the frame that changed, 0..1
        bool   forced{false};          ///< true when the periodic override fired
        cv::Rect motion_bbox;          ///< bounding box of movement, in FRAME coords
    };

    /// Test a frame. Cheap: runs at 160x90 greyscale regardless of input size.
    [[nodiscard]] Result check(const Frame& frame);

    /// Forget the learned background. Call after a stream reconnects — the
    /// scene may have changed completely while we were disconnected.
    void reset();

    [[nodiscard]] std::uint64_t frames_checked() const noexcept { return checked_; }
    [[nodiscard]] std::uint64_t frames_passed() const noexcept  { return passed_; }

    /// Share of frames that survived the gate. The headline efficiency number:
    /// 0.08 means the detector ran on 8% of frames, i.e. a 12x saving.
    [[nodiscard]] double pass_rate() const noexcept {
        return checked_ > 0 ? static_cast<double>(passed_) /
                                  static_cast<double>(checked_)
                            : 0.0;
    }

private:
    MotionGateConfig cfg_;

    cv::Mat background_;   ///< CV_32FC1 running average
    cv::Mat gray_full_;    ///< scratch buffers, reused to avoid per-frame alloc
    cv::Mat gray_;
    cv::Mat gray32_;
    cv::Mat diff_;
    cv::Mat mask_;

    TimePoint last_forced_{};
    bool      initialised_{false};

    std::uint64_t checked_{0};
    std::uint64_t passed_{0};
};

}  // namespace argus::vision
