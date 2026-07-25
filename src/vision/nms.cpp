#include "argus/vision/nms.hpp"

#include <algorithm>
#include <numeric>

namespace argus::vision {

std::vector<std::size_t> nms_indices(const std::vector<BBox>&  boxes,
                                     const std::vector<float>& scores,
                                     float                     iou_threshold,
                                     std::size_t               max_output) {
    std::vector<std::size_t> keep;
    if (boxes.empty() || boxes.size() != scores.size()) {
        return keep;
    }

    // Sort indices by score, descending. We sort indices rather than the boxes
    // themselves so the caller's parallel arrays (keypoints, class ids) stay
    // addressable by the original index.
    std::vector<std::size_t> order(boxes.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(),
              [&scores](std::size_t a, std::size_t b) {
                  return scores[a] > scores[b];
              });

    std::vector<bool> suppressed(boxes.size(), false);
    keep.reserve(std::min(max_output, boxes.size()));

    for (std::size_t i = 0; i < order.size() && keep.size() < max_output; ++i) {
        const std::size_t idx = order[i];
        if (suppressed[idx]) {
            continue;
        }

        keep.push_back(idx);

        // Everything below this box in the score order that overlaps it too
        // much is a duplicate of the same object.
        for (std::size_t j = i + 1; j < order.size(); ++j) {
            const std::size_t other = order[j];
            if (suppressed[other]) {
                continue;
            }
            if (boxes[idx].iou(boxes[other]) > iou_threshold) {
                suppressed[other] = true;
            }
        }
    }

    return keep;
}

std::vector<Detection> nms(std::vector<Detection> dets, float iou_threshold,
                           std::size_t max_output) {
    if (dets.size() <= 1) {
        return dets;
    }

    std::vector<BBox>  boxes;
    std::vector<float> scores;
    boxes.reserve(dets.size());
    scores.reserve(dets.size());
    for (const auto& d : dets) {
        boxes.push_back(d.box);
        scores.push_back(d.score);
    }

    const std::vector<std::size_t> keep =
        nms_indices(boxes, scores, iou_threshold, max_output);

    std::vector<Detection> out;
    out.reserve(keep.size());
    for (const std::size_t i : keep) {
        out.push_back(dets[i]);
    }
    return out;
}

std::vector<Detection> nms_per_class(std::vector<Detection> dets,
                                     float                  iou_threshold,
                                     std::size_t            max_output) {
    if (dets.size() <= 1) {
        return dets;
    }

    // Group by class, run NMS within each group, then merge.
    //
    // The alternative trick — offsetting each class's boxes by a large
    // per-class constant so cross-class IoU is always zero, then running a
    // single NMS — is what most implementations do. It is cleverer and it makes
    // the code unreadable for no measurable gain at our box counts.
    std::vector<int> classes;
    for (const auto& d : dets) {
        const int c = static_cast<int>(d.cls);
        if (std::find(classes.begin(), classes.end(), c) == classes.end()) {
            classes.push_back(c);
        }
    }

    std::vector<Detection> out;
    out.reserve(dets.size());

    for (const int c : classes) {
        std::vector<Detection> group;
        for (const auto& d : dets) {
            if (static_cast<int>(d.cls) == c) {
                group.push_back(d);
            }
        }
        std::vector<Detection> kept = nms(std::move(group), iou_threshold, max_output);
        out.insert(out.end(), kept.begin(), kept.end());
    }

    // Restore a global confidence ordering, then apply the overall cap.
    std::sort(out.begin(), out.end(),
              [](const Detection& a, const Detection& b) { return a.score > b.score; });
    if (out.size() > max_output) {
        out.resize(max_output);
    }
    return out;
}

}  // namespace argus::vision
