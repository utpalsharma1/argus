// ---------------------------------------------------------------------------
// argus/vision/detector.hpp
//
// Rung two of the cascade: "is there a person in this picture, and where?"
//
// Plain English: this is the actual neural network. We did not train it and we
// are not pretending to have — object detection on everyday objects is a solved,
// commodity problem, and reinventing it would be a worse use of the time than
// building the reasoning layer that sits on top. What we own is everything
// around it: when it runs, what it runs on, how fast, and what happens next.
//
// The model is YOLOv8-nano, run through ONNX Runtime.
//
//   ONNX  is an interchange format for neural networks — a "PDF for models".
//         Trained in Python with PyTorch, exported once, then run anywhere
//         without Python present.
//   ONNX Runtime is Microsoft's engine that executes those files. It is itself
//         C++ underneath, so calling it from C++ removes a layer rather than
//         adding one.
//
// This class is NOT thread-safe. Each inference worker owns its own Detector,
// which also gives each one its own memory arena and avoids lock contention
// inside the runtime.
// ---------------------------------------------------------------------------
#pragma once

#include <memory>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::vision {

class Detector {
public:
    /// @param cfg           model path, thresholds, input size
    /// @param intra_threads threads ONNX Runtime may use inside one inference.
    ///                      Keep low (1-2) when several Detectors run in
    ///                      parallel, or they fight each other for cores.
    Detector(DetectorConfig cfg, int intra_threads);
    ~Detector();

    Detector(const Detector&)            = delete;
    Detector& operator=(const Detector&) = delete;
    Detector(Detector&&) noexcept;
    Detector& operator=(Detector&&) noexcept;

    /// Run detection on a BGR frame. Returns boxes in the frame's own pixel
    /// coordinates, already filtered by confidence, class and NMS.
    [[nodiscard]] std::vector<Detection> detect(const cv::Mat& bgr);

    /// Model input resolution, for logging and the benchmark harness.
    [[nodiscard]] int input_size() const noexcept;

    /// Human-readable description of the loaded model, for the startup banner.
    [[nodiscard]] std::string describe() const;

private:
    struct Impl;                      ///< hides the ONNX Runtime headers
    std::unique_ptr<Impl> impl_;
};

}  // namespace argus::vision
