#include "argus/vision/pose_estimator.hpp"

#include <algorithm>
#include <sstream>
#include <stdexcept>

#include <onnxruntime_cxx_api.h>

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"
#include "argus/vision/nms.hpp"
#include "argus/vision/preprocess.hpp"

namespace argus::vision {
namespace {
constexpr const char* kMod = "pose";

/// YOLOv8-pose output attributes: 4 box values, 1 person confidence, then
/// 17 keypoints of (x, y, visibility).
constexpr std::size_t kBoxAttrs  = 4;
constexpr std::size_t kConfAttrs = 1;
constexpr std::size_t kKpAttrs   = kNumKeypoints * 3;
constexpr std::size_t kExpectedAttrs = kBoxAttrs + kConfAttrs + kKpAttrs;  // 56
}  // namespace

struct PoseEstimator::Impl {
    PoseConfig cfg;

    static Ort::Env& env() {
        static Ort::Env instance{ORT_LOGGING_LEVEL_WARNING, "argus-pose"};
        return instance;
    }

    std::unique_ptr<Ort::Session>    session;
    Ort::AllocatorWithDefaultOptions allocator;

    std::string              input_name;
    std::string              output_name;
    std::vector<const char*> input_names;
    std::vector<const char*> output_names;
    std::vector<std::int64_t> input_shape;

    cv::Mat            letterboxed;
    std::vector<float> input_values;

    bool channels_first{true};

    Impl(PoseConfig c, int intra_threads) : cfg{std::move(c)} {
        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(std::max(1, intra_threads));
        opts.SetInterOpNumThreads(1);
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        opts.EnableCpuMemArena();
        opts.EnableMemPattern();

        try {
            session = std::make_unique<Ort::Session>(env(), cfg.model_path.c_str(), opts);
        } catch (const Ort::Exception& e) {
            throw std::runtime_error{"failed to load pose model '" + cfg.model_path +
                                     "': " + e.what() +
                                     "\n  Did you run ./scripts/fetch_models.sh ?"};
        }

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

        if (input_shape.size() == 4) {
            if (input_shape[0] <= 0) input_shape[0] = 1;
            if (input_shape[2] <= 0) input_shape[2] = cfg.input_size;
            if (input_shape[3] <= 0) input_shape[3] = cfg.input_size;
            cfg.input_size = static_cast<int>(input_shape[2]);
        }

        const auto out_shape = session->GetOutputTypeInfo(0)
                                   .GetTensorTypeAndShapeInfo()
                                   .GetShape();
        if (out_shape.size() == 3) {
            channels_first = (out_shape[1] < out_shape[2]);
            const std::size_t attrs = static_cast<std::size_t>(
                channels_first ? out_shape[1] : out_shape[2]);
            if (attrs != kExpectedAttrs) {
                LOG_WARN(kMod, "unexpected attribute count " << attrs
                                                             << " (expected "
                                                             << kExpectedAttrs
                                                             << ") — is this a "
                                                                "yolov8-pose model?");
            }
        }

        LOG_INFO(kMod, "loaded " << cfg.model_path << " at " << cfg.input_size
                                 << "x" << cfg.input_size);
    }

    std::vector<PosedPerson> run(const cv::Mat& bgr) {
        if (bgr.empty()) {
            return {};
        }

        LetterboxInfo lb;
        {
            metrics::ScopedTimer t{metrics::histogram("vision.pose.preprocess")};
            lb = letterbox(bgr, letterboxed, cfg.input_size);
            to_chw_float(letterboxed, input_values);
        }

        std::vector<Ort::Value> outputs;
        {
            metrics::ScopedTimer t{metrics::histogram("vision.pose.inference")};

            const Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(
                OrtDeviceAllocator, OrtMemTypeCPU);

            Ort::Value input = Ort::Value::CreateTensor<float>(
                mem, input_values.data(), input_values.size(),
                input_shape.data(), input_shape.size());

            outputs = session->Run(Ort::RunOptions{nullptr},
                                   input_names.data(), &input, 1,
                                   output_names.data(), 1);
        }

        if (outputs.empty()) {
            return {};
        }

        metrics::ScopedTimer t{metrics::histogram("vision.pose.postprocess")};

        const float* data  = outputs[0].GetTensorData<float>();
        const auto   shape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
        if (shape.size() != 3) {
            return {};
        }

        const std::size_t attrs   = static_cast<std::size_t>(
            channels_first ? shape[1] : shape[2]);
        const std::size_t anchors = static_cast<std::size_t>(
            channels_first ? shape[2] : shape[1]);

        if (attrs < kExpectedAttrs) {
            return {};
        }

        std::vector<BBox>  boxes;
        std::vector<float> scores;
        std::vector<Pose>  poses;

        for (std::size_t i = 0; i < anchors; ++i) {
            auto attr = [&](std::size_t a) -> float {
                return channels_first ? data[a * anchors + i] : data[i * attrs + a];
            };

            const float conf = attr(4);
            if (conf < cfg.keypoint_threshold) {
                continue;
            }

            const BBox box = undo_letterbox(attr(0), attr(1), attr(2), attr(3), lb);

            // Keypoints on a tiny figure are noise, and acting on noise is
            // worse than abstaining: a jittering 40-pixel skeleton will happily
            // report 8 m/s wrist speeds.
            if (box.h < cfg.min_person_height_px) {
                continue;
            }

            Pose pose;
            for (std::size_t k = 0; k < kNumKeypoints; ++k) {
                const std::size_t base = kBoxAttrs + kConfAttrs + k * 3;
                const PixelPoint  p =
                    undo_letterbox_point(attr(base), attr(base + 1), lb);
                pose.kp[k].x     = p.x;
                pose.kp[k].y     = p.y;
                pose.kp[k].score = attr(base + 2);
            }

            boxes.push_back(box);
            scores.push_back(conf);
            poses.push_back(pose);
        }

        // Suppress duplicates by index so each surviving box keeps its own
        // skeleton — this is exactly why nms_indices() exists separately.
        const std::vector<std::size_t> keep =
            nms_indices(boxes, scores, 0.45F, 64);

        std::vector<PosedPerson> result;
        result.reserve(keep.size());
        for (const std::size_t idx : keep) {
            PosedPerson p;
            p.box   = boxes[idx];
            p.score = scores[idx];
            p.pose  = poses[idx];
            result.push_back(p);
        }

        metrics::counter("vision.pose.people").inc(result.size());
        return result;
    }
};

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------
PoseEstimator::PoseEstimator(PoseConfig cfg, int intra_threads)
    : impl_{std::make_unique<Impl>(std::move(cfg), intra_threads)} {}

PoseEstimator::~PoseEstimator() = default;
PoseEstimator::PoseEstimator(PoseEstimator&&) noexcept = default;
PoseEstimator& PoseEstimator::operator=(PoseEstimator&&) noexcept = default;

std::vector<PosedPerson> PoseEstimator::estimate(const cv::Mat& bgr) {
    metrics::ScopedTimer t{metrics::histogram("vision.pose.total")};
    return impl_->run(bgr);
}

bool PoseEstimator::should_run(const PoseConfig&             cfg,
                               const std::vector<Detection>& dets,
                               double closest_pair_distance_m) {
    if (!cfg.enabled) {
        return false;
    }

    // Count people large enough for pose to be meaningful.
    int usable = 0;
    for (const auto& d : dets) {
        if (d.cls == ObjectClass::Person && d.box.h >= cfg.min_person_height_px) {
            ++usable;
        }
    }

    if (usable < cfg.min_people_in_frame) {
        return false;
    }

    // Two people close together is the interesting case — that is where
    // interactions happen. A lone person still gets pose (falls matter), but a
    // proximity trigger means a crowded scene escalates automatically.
    if (usable >= 2 && closest_pair_distance_m <= cfg.trigger_proximity_m) {
        return true;
    }

    return usable >= cfg.min_people_in_frame;
}

std::string PoseEstimator::describe() const {
    std::ostringstream oss;
    oss << impl_->cfg.model_path << " (" << impl_->cfg.input_size << "x"
        << impl_->cfg.input_size << ", kp>=" << impl_->cfg.keypoint_threshold << ")";
    return oss.str();
}

}  // namespace argus::vision
