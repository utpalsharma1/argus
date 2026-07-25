// ---------------------------------------------------------------------------
// argus/vision/preprocess.hpp
//
// Turning a camera frame into the exact numbers a neural network expects, and
// mapping its answers back to the original picture.
//
// Plain English: the network was trained on square images of one fixed size,
// say 416x416. Camera frames are wide rectangles, say 640x360. You cannot just
// squash a wide picture into a square — everyone in it becomes short and fat,
// which is not what the network learned people look like, and accuracy falls
// off a cliff.
//
// So we "letterbox": shrink the picture until it fits inside the square while
// keeping its proportions, then fill the leftover strips with grey. Exactly
// like a widescreen film on a 4:3 television.
//
// Afterwards the network reports boxes in *its* 416x416 coordinate system, and
// we have to undo the shrink and the padding to place them back on the original
// frame. Getting this inverse wrong is the classic bug: boxes appear offset or
// scaled, and everything downstream quietly computes nonsense.
// ---------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include "argus/core/types.hpp"

namespace argus::vision {

/// Everything needed to undo a letterbox transform.
struct LetterboxInfo {
    float scale{1.0F};   ///< how much the source was shrunk
    int   pad_x{0};      ///< grey border on the left
    int   pad_y{0};      ///< grey border on the top
    int   src_w{0};
    int   src_h{0};
};

/// Resize `src` into a `target` x `target` square, preserving aspect ratio and
/// padding with neutral grey.
///
/// 114 is the padding value used by the YOLO training pipeline. Matching it
/// matters: the network has seen millions of images padded with exactly this
/// grey and treats it as "nothing here". Padding with black instead produces
/// spurious edge detections along the seam.
inline LetterboxInfo letterbox(const cv::Mat& src, cv::Mat& dst, int target) {
    LetterboxInfo info;
    info.src_w = src.cols;
    info.src_h = src.rows;

    const float scale = std::min(static_cast<float>(target) / static_cast<float>(src.cols),
                                 static_cast<float>(target) / static_cast<float>(src.rows));
    info.scale = scale;

    const int new_w = static_cast<int>(std::round(static_cast<float>(src.cols) * scale));
    const int new_h = static_cast<int>(std::round(static_cast<float>(src.rows) * scale));

    info.pad_x = (target - new_w) / 2;
    info.pad_y = (target - new_h) / 2;

    // INTER_LINEAR is the right speed/quality point here. INTER_AREA is better
    // for large downscales but measurably slower, and the network is tolerant.
    cv::Mat resized;
    cv::resize(src, resized, cv::Size{new_w, new_h}, 0, 0, cv::INTER_LINEAR);

    dst.create(target, target, src.type());
    dst.setTo(cv::Scalar{114, 114, 114});

    resized.copyTo(dst(cv::Rect{info.pad_x, info.pad_y, new_w, new_h}));
    return info;
}

/// Convert an 8-bit BGR image into the flat float array ONNX Runtime wants:
/// NCHW layout, RGB channel order, values scaled to 0..1.
///
/// Three separate conversions happen here, and all three are mandatory:
///   * BGR -> RGB, because OpenCV stores blue first and the network was trained
///     on red first. Skip it and the model still runs, still outputs plausible
///     numbers, and is quietly much worse — a nasty bug precisely because
///     nothing crashes.
///   * 0..255 -> 0..1, the normalisation the model was trained with.
///   * Interleaved pixels -> planar channels (all reds, then all greens, then
///     all blues), which is what convolution kernels expect.
inline void to_chw_float(const cv::Mat& bgr, std::vector<float>& out) {
    const int h = bgr.rows;
    const int w = bgr.cols;
    const std::size_t plane = static_cast<std::size_t>(h) * static_cast<std::size_t>(w);

    out.resize(plane * 3);

    float* r_plane = out.data();
    float* g_plane = out.data() + plane;
    float* b_plane = out.data() + plane * 2;

    constexpr float kInv255 = 1.0F / 255.0F;

    for (int y = 0; y < h; ++y) {
        const auto* row = bgr.ptr<cv::Vec3b>(y);
        const std::size_t base = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const cv::Vec3b& px = row[x];
            const std::size_t i = base + static_cast<std::size_t>(x);
            b_plane[i] = static_cast<float>(px[0]) * kInv255;  // OpenCV: B
            g_plane[i] = static_cast<float>(px[1]) * kInv255;  // OpenCV: G
            r_plane[i] = static_cast<float>(px[2]) * kInv255;  // OpenCV: R
        }
    }
}

/// Map a box from letterboxed network coordinates back onto the original frame.
inline BBox undo_letterbox(float cx, float cy, float w, float h,
                           const LetterboxInfo& info) {
    // Network gives centre + size; convert to corner + size, remove the padding,
    // then undo the shrink.
    const float x0 = (cx - w * 0.5F - static_cast<float>(info.pad_x)) / info.scale;
    const float y0 = (cy - h * 0.5F - static_cast<float>(info.pad_y)) / info.scale;
    const float bw = w / info.scale;
    const float bh = h / info.scale;

    BBox box{x0, y0, bw, bh};
    box.clip_to(info.src_w, info.src_h);
    return box;
}

/// Map a single point (a pose keypoint) back onto the original frame.
inline PixelPoint undo_letterbox_point(float x, float y, const LetterboxInfo& info) {
    return PixelPoint{(x - static_cast<float>(info.pad_x)) / info.scale,
                      (y - static_cast<float>(info.pad_y)) / info.scale};
}

}  // namespace argus::vision
