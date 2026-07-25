#include "argus/vision/detector.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <stdexcept>

#include <onnxruntime_cxx_api.h>

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"
#include "argus/vision/nms.hpp"
#include "argus/vision/preprocess.hpp"

namespace argus::vision {
namespace {
constexpr const char* kMod = "detector";
}

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------
struct Detector::Impl {
    DetectorConfig cfg;

    // One process-wide Env. ONNX Runtime documents that a single Env should be
    // shared by all sessions; creating one per session wastes memory and
    // duplicates its internal thread pools.
    static Ort::Env& env() {
        static Ort::Env instance{ORT_LOGGING_LEVEL_WARNING, "argus"};
        return instance;
    }

    std::unique_ptr<Ort::Session> session;
    Ort::AllocatorWithDefaultOptions allocator;

    std::string input_name;
    std::string output_name;
    std::vector<const char*> input_names;
    std::vector<const char*> output_names;

    std::vector<std::int64_t> input_shape;   ///< {1, 3, S, S}
    std::vector<std::int64_t> output_shape;  ///< {1, 4+nc, anchors} typically

    // Scratch buffers, reused across calls. Allocating ~2 MB per frame would
    // dominate the profile at 12 fps across 8 streams.
    cv::Mat            letterboxed;
    std::vector<float> input_tensor_values;

    int num_classes{80};
    bool channels_first{true};  ///< true for [1, 84, N]; false for [1, N, 84]

    explicit Impl(DetectorConfig c, int intra_threads) : cfg{std::move(c)} {
        Ort::SessionOptions opts;

        // Threads used *inside* a single inference (parallelising one
        // convolution). With several Detectors running concurrently we keep
        // this small so they do not oversubscribe the CPU and spend their time
        // context-switching.
        opts.SetIntraOpNumThreads(std::max(1, intra_threads));

        // Threads used to run independent branches of the graph in parallel.
        // YOLO is essentially a single chain, so extra threads here buy nothing.
        opts.SetInterOpNumThreads(1);

        // Constant folding, operator fusion, layout optimisation. Costs a
        // second or two at load time and is free thereafter.
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

        // Reuse the arena between runs rather than returning memory to the OS.
        opts.EnableCpuMemArena();
        opts.EnableMemPattern();

        try {
            session = std::make_unique<Ort::Session>(env(), cfg.model_path.c_str(), opts);
        } catch (const Ort::Exception& e) {
            throw std::runtime_error{"failed to load model '" + cfg.model_path +
                                     "': " + e.what() +
                                     "\n  Did you run ./scripts/fetch_models.sh ?"};
        }

        // ---- Discover the model's input and output ------------------------
        // Names are not hardcoded because different export tool versions emit
        // different ones ("images", "input", "input.1", ...). Asking the model
        // costs nothing and stops a model upgrade from breaking the build.
        {
            const Ort::AllocatedStringPtr in =
                session->GetInputNameAllocated(0, allocator);
            input_name = in.get();

            const Ort::AllocatedStringPtr out =
                session->GetOutputNameAllocated(0, allocator);
            output_name = out.get();
        }
        input_names  = {input_name.c_str()};
        output_names = {output_name.c_str()};

        input_shape = session->GetInputTypeInfo(0)
                          .GetTensorTypeAndShapeInfo()
                          .GetShape();
        output_shape = session->GetOutputTypeInfo(0)
                           .GetTensorTypeAndShapeInfo()
                           .GetShape();

        // A dynamic axis is reported as -1. Pin it to the configured size.
        if (input_shape.size() == 4) {
            if (input_shape[2] <= 0) {
                input_shape[2] = cfg.input_size;
            }
            if (input_shape[3] <= 0) {
                input_shape[3] = cfg.input_size;
            }
            if (input_shape[0] <= 0) {
                input_shape[0] = 1;
            }
            cfg.input_size = static_cast<int>(input_shape[2]);
        }

        // ---- Work out the output layout ------------------------------------
        // YOLOv8 emits [1, 4 + num_classes, num_anchors]. Some exporters
        // transpose it to [1, num_anchors, 4 + num_classes]. The anchor count
        // is always far larger than the attribute count, so whichever dimension
        // is smaller is the attribute dimension.
        if (output_shape.size() == 3) {
            const std::int64_t d1 = output_shape[1];
            const std::int64_t d2 = output_shape[2];
            channels_first = (d1 < d2);
            const std::int64_t attrs = channels_first ? d1 : d2;
            num_classes = static_cast<int>(attrs) - 4;
        }

        if (num_classes <= 0) {
            throw std::runtime_error{
                "unexpected model output shape — is this a YOLOv8 detection "
                "model? Expected [1, 4+classes, anchors]."};
        }

        LOG_INFO(kMod, "loaded " << cfg.model_path << "  input=" << input_name
                                 << " " << cfg.input_size << "x" << cfg.input_size
                                 << "  output=" << output_name << " ["
                                 << output_shape[0] << "," << output_shape[1]
                                 << "," << output_shape[2] << "]"
                                 << "  classes=" << num_classes
                                 << "  layout=" << (channels_first ? "CHW" : "HWC"));
    }

    [[nodiscard]] bool class_wanted(int cls) const {
        if (cfg.classes_of_interest.empty()) {
            return true;
        }
        return std::find(cfg.classes_of_interest.begin(),
                         cfg.classes_of_interest.end(),
                         cls) != cfg.classes_of_interest.end();
    }

    std::vector<Detection> run(const cv::Mat& bgr) {
        if (bgr.empty()) {
            return {};
        }

        // ---- Preprocess ----------------------------------------------------
        LetterboxInfo lb;
        {
            metrics::ScopedTimer t{metrics::histogram("vision.detect.preprocess")};
            lb = letterbox(bgr, letterboxed, cfg.input_size);
            to_chw_float(letterboxed, input_tensor_values);
        }

        // ---- Inference -----------------------------------------------------
        std::vector<Ort::Value> outputs;
        {
            metrics::ScopedTimer t{metrics::histogram("vision.detect.inference")};

            const Ort::MemoryInfo mem_info = Ort::MemoryInfo::CreateCpu(
                OrtDeviceAllocator, OrtMemTypeCPU);

            Ort::Value input = Ort::Value::CreateTensor<float>(
                mem_info, input_tensor_values.data(), input_tensor_values.size(),
                input_shape.data(), input_shape.size());

            outputs = session->Run(Ort::RunOptions{nullptr},
                                   input_names.data(), &input, 1,
                                   output_names.data(), 1);
        }

        if (outputs.empty()) {
            return {};
        }

        // ---- Decode --------------------------------------------------------
        metrics::ScopedTimer t{metrics::histogram("vision.detect.postprocess")};

        const float* data = outputs[0].GetTensorData<float>();
        const auto   shape =
            outputs[0].GetTensorTypeAndShapeInfo().GetShape();

        if (shape.size() != 3) {
            return {};
        }

        const std::size_t attrs   = static_cast<std::size_t>(
            channels_first ? shape[1] : shape[2]);
        const std::size_t anchors = static_cast<std::size_t>(
            channels_first ? shape[2] : shape[1]);

        const float min_h = cfg.min_box_height_fraction *
                            static_cast<float>(bgr.rows);

        std::vector<Detection> candidates;
        candidates.reserve(64);

        for (std::size_t i = 0; i < anchors; ++i) {
            // Indexing differs between the two layouts. In channels-first,
            // attribute a of anchor i lives at data[a * anchors + i]; in
            // channels-last it is data[i * attrs + a].
            auto attr = [&](std::size_t a) -> float {
                return channels_first ? data[a * anchors + i]
                                      : data[i * attrs + a];
            };

            // YOLOv8 has no separate objectness score — the class score IS the
            // confidence. (YOLOv5 had one, which is why so much copy-pasted
            // decoding code is subtly wrong for v8.)
            int   best_cls   = -1;
            float best_score = 0.0F;
            for (std::size_t c = 0; c < attrs - 4; ++c) {
                const float s = attr(4 + c);
                if (s > best_score) {
                    best_score = s;
                    best_cls   = static_cast<int>(c);
                }
            }

            if (best_score < cfg.confidence_threshold || best_cls < 0) {
                continue;
            }
            if (!class_wanted(best_cls)) {
                continue;
            }

            const BBox box = undo_letterbox(attr(0), attr(1), attr(2), attr(3), lb);

            // Reject slivers. A box a few pixels tall at the horizon carries no
            // usable information and only pollutes the tracker.
            if (box.h < min_h || box.w <= 1.0F || box.h <= 1.0F) {
                continue;
            }

            Detection det;
            det.box   = box;
            det.score = best_score;
            det.cls   = static_cast<ObjectClass>(best_cls);
            candidates.push_back(det);

            if (candidates.size() >= static_cast<std::size_t>(cfg.max_detections) * 4) {
                break;  // pathological frame guard
            }
        }

        std::vector<Detection> result =
            nms_per_class(std::move(candidates), cfg.nms_iou_threshold,
                          static_cast<std::size_t>(cfg.max_detections));

        metrics::counter("vision.detections").inc(result.size());
        return result;
    }
};

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------
Detector::Detector(DetectorConfig cfg, int intra_threads)
    : impl_{std::make_unique<Impl>(std::move(cfg), intra_threads)} {}

Detector::~Detector() = default;
Detector::Detector(Detector&&) noexcept = default;
Detector& Detector::operator=(Detector&&) noexcept = default;

std::vector<Detection> Detector::detect(const cv::Mat& bgr) {
    metrics::ScopedTimer t{metrics::histogram("vision.detect.total")};
    return impl_->run(bgr);
}

int Detector::input_size() const noexcept { return impl_->cfg.input_size; }

std::string Detector::describe() const {
    std::ostringstream oss;
    oss << impl_->cfg.model_path << " (" << impl_->cfg.input_size << "x"
        << impl_->cfg.input_size << ", " << impl_->num_classes << " classes, conf>="
        << impl_->cfg.confidence_threshold << ")";
    return oss.str();
}

}  // namespace argus::vision
