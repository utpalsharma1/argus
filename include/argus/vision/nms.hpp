// ---------------------------------------------------------------------------
// argus/vision/nms.hpp
//
// Non-Maximum Suppression.
//
// Plain English: an object detector does not produce one box per person. It
// produces dozens of overlapping boxes around each person, all saying "person,
// probably here", with slightly different confidence. NMS is the cleanup step
// that collapses each cluster of overlapping boxes down to the single best one.
//
// Without it, one person walking through frame becomes fourteen "people", the
// tracker assigns them fourteen identities, the crowd rule fires, and the
// system alerts on a single pedestrian.
//
// The algorithm is greedy and simple:
//   1. Sort every box by confidence, highest first.
//   2. Take the best remaining box and keep it.
//   3. Delete every box that overlaps it by more than a threshold.
//   4. Repeat until nothing is left.
//
// Overlap is measured as Intersection over Union — the shared area divided by
// the combined area. 1.0 means identical boxes, 0.0 means no overlap.
//
// Complexity is O(n²) in the worst case, which sounds alarming until you note
// that n is the number of boxes that survived the confidence threshold —
// typically under 50. A cleverer algorithm would be slower in practice because
// of its constant factors.
// ---------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <vector>

#include "argus/core/types.hpp"

namespace argus::vision {

/// Standard greedy NMS across all boxes, ignoring class.
///
/// @param dets          candidate detections
/// @param iou_threshold boxes overlapping a kept box by more than this are
///                      discarded. 0.45 is the usual value: lower is more
///                      aggressive (risks deleting two genuinely adjacent
///                      people), higher leaves duplicates.
/// @param max_output    hard cap on results, as a denial-of-service guard —
///                      a pathological frame must not make us allocate forever.
/// @return the surviving detections, highest confidence first.
[[nodiscard]] std::vector<Detection> nms(std::vector<Detection> dets,
                                         float       iou_threshold,
                                         std::size_t max_output = 300);

/// Class-aware NMS: boxes only suppress other boxes of the same class.
///
/// Needed because a person carrying a backpack legitimately produces two
/// heavily-overlapping boxes of different classes. Plain NMS would delete one.
[[nodiscard]] std::vector<Detection> nms_per_class(std::vector<Detection> dets,
                                                   float       iou_threshold,
                                                   std::size_t max_output = 300);

/// Indices of `boxes` that survive NMS, given parallel `scores`.
/// Exposed separately because the pose estimator needs to suppress boxes while
/// keeping its keypoint arrays aligned by index.
[[nodiscard]] std::vector<std::size_t> nms_indices(const std::vector<BBox>&  boxes,
                                                   const std::vector<float>& scores,
                                                   float       iou_threshold,
                                                   std::size_t max_output = 300);

}  // namespace argus::vision
