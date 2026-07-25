#include "argus/track/tracker.hpp"

#include <algorithm>
#include <cmath>

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"
#include "argus/track/assignment.hpp"

namespace argus::track {
namespace {
constexpr const char* kMod = "track";
}

const char* to_string(TrackState s) noexcept {
    switch (s) {
        case TrackState::Tentative: return "tentative";
        case TrackState::Confirmed: return "confirmed";
        case TrackState::Lost:      return "lost";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// Track
// ---------------------------------------------------------------------------
Track::Track(TrackId id, const Detection& det, TimePoint now,
             const TrackerConfig& cfg)
    : id_{id},
      cls_{det.cls},
      kf_{det.box, cfg.process_noise, cfg.measurement_noise},
      min_hits_{cfg.min_hits},
      last_score_{det.score},
      created_at_{now},
      last_seen_{now} {
    Observation obs;
    obs.at   = now;
    obs.box  = det.box;
    obs.feet = det.box.feet();
    history_.push_back(obs);
}

void Track::predict(double dt) {
    kf_.predict(dt);
    ++age_;
    ++time_since_update_;

    if (time_since_update_ > 0 && state_ == TrackState::Confirmed) {
        state_ = TrackState::Lost;
    }
}

void Track::update(const Detection& det, TimePoint now,
                   const geometry::GroundPlane& ground, double smoothing_alpha,
                   double history_window_s) {
    kf_.update(det.box);

    ++hits_;
    time_since_update_ = 0;
    last_score_        = det.score;
    last_seen_         = now;
    cls_               = det.cls;

    if (hits_ >= min_hits_) {
        state_ = TrackState::Confirmed;
    } else if (state_ == TrackState::Lost) {
        state_ = TrackState::Confirmed;
    }

    // ---- Build the observation -------------------------------------------
    Observation obs;
    obs.at   = now;
    obs.box  = kf_.box();          // filtered, not raw — this is the smoothed estimate
    obs.feet = obs.box.feet();

    // to_ground_best, NOT to_ground. On an uncalibrated camera the homography
    // does not exist, and returning nothing here silently disables every rule
    // that compares two people's positions — approach, tailgating, crowding,
    // loitering. They do not degrade, they simply never fire, with no error
    // anywhere. The pinhole fallback is much less accurate but keeps them alive.
    obs.ground = ground.to_ground_best(obs.feet, obs.box.h);

    // ---- Speed ------------------------------------------------------------
    // The Kalman filter already gives velocity in pixels per second. Convert to
    // metres per second at this specific image location, because the scale is
    // different in different parts of the frame.
    const cv::Point2d v_px = kf_.velocity_px_s();
    const double speed_px_s = std::sqrt(v_px.x * v_px.x + v_px.y * v_px.y);

    const double instant_mps =
        ground.pixel_speed_to_mps(obs.feet, speed_px_s, obs.box.h);

    // Exponential moving average on top of the Kalman output. Belt and braces:
    // the filter smooths the *position*, this smooths the *speed*, and speed is
    // what the rules threshold on. A single bad frame must not produce a
    // momentary 9 m/s reading that trips the running rule.
    if (history_.size() < 2) {
        speed_mps_ = instant_mps;
    } else {
        speed_mps_ = smoothing_alpha * instant_mps +
                     (1.0 - smoothing_alpha) * speed_mps_;
    }
    obs.speed_mps = speed_mps_;

    history_.push_back(obs);

    // ---- Trim history -----------------------------------------------------
    // Bounded memory regardless of how long someone stays in view. Without
    // this, a person loitering for an hour accumulates 43,000 observations.
    while (history_.size() > 1 &&
           ms_between(history_.front().at, now) / 1000.0 > history_window_s) {
        history_.pop_front();
    }
}

void Track::mark_missed() {
    // Nothing to do beyond what predict() already did; the method exists so the
    // update loop reads symmetrically and so the behaviour has one obvious home
    // if it ever needs to grow.
}

void Track::attach_pose(const Pose& pose) {
    if (history_.empty()) {
        return;
    }
    history_.back().has_pose = true;
    history_.back().pose     = pose;
}

std::optional<GroundPoint> Track::ground() const {
    if (history_.empty()) {
        return std::nullopt;
    }
    return history_.back().ground;
}

// ---------------------------------------------------------------------------
// Tracker
// ---------------------------------------------------------------------------
Tracker::Tracker(TrackerConfig cfg) : cfg_{std::move(cfg)} {}

void Tracker::reset() {
    tracks_.clear();
    have_last_update_ = false;
}

void Tracker::update(const std::vector<Detection>& dets, TimePoint now,
                     const geometry::GroundPlane& ground,
                     const RulesConfig& rules) {
    metrics::ScopedTimer timer{metrics::histogram("track.update")};

    // ---- 1. Predict --------------------------------------------------------
    double dt = 1.0 / 12.0;  // sensible default for the very first frame
    if (have_last_update_) {
        dt = ms_between(last_update_, now) / 1000.0;
    }
    last_update_      = now;
    have_last_update_ = true;

    for (auto& t : tracks_) {
        t.predict(dt);
    }

    // ---- 2. Match ----------------------------------------------------------
    if (!tracks_.empty() && !dets.empty()) {
        // Cost matrix: rows are existing tracks, columns are new detections.
        // Cost is 1 - IoU, so a perfect overlap costs 0 and no overlap costs 1.
        //
        // Pairs that overlap less than the threshold are marked kForbidden
        // rather than simply expensive. Without that, the optimiser will
        // happily pair a track with a detection on the other side of the frame
        // just because doing so lets it save a little elsewhere — the total is
        // minimised, but the individual pairing is absurd.
        std::vector<std::vector<double>> cost(
            tracks_.size(), std::vector<double>(dets.size(), kForbidden));

        for (std::size_t i = 0; i < tracks_.size(); ++i) {
            const BBox tb = tracks_[i].box();
            for (std::size_t j = 0; j < dets.size(); ++j) {
                // Class must agree. A "person" track must never be handed a
                // "car" detection just because the boxes happen to overlap.
                if (tracks_[i].cls() != dets[j].cls) {
                    continue;
                }
                const float iou = tb.iou(dets[j].box);
                if (iou >= cfg_.iou_match_threshold) {
                    cost[i][j] = 1.0 - static_cast<double>(iou);
                }
            }
        }

        const Assignment assign = solve_assignment(cost);

        std::vector<bool> det_used(dets.size(), false);

        for (std::size_t i = 0; i < tracks_.size(); ++i) {
            const int j = assign.row_to_col[i];
            if (j < 0) {
                tracks_[i].mark_missed();
                continue;
            }
            const auto jj = static_cast<std::size_t>(j);

            // The solver may still return a forbidden pairing when it has no
            // alternative, so the threshold is enforced again here.
            if (cost[i][jj] >= kForbidden) {
                tracks_[i].mark_missed();
                continue;
            }

            tracks_[i].update(dets[jj], now, ground, rules.velocity_smoothing_alpha,
                              rules.history_window_s);
            det_used[jj] = true;
        }

        // ---- 3. Birth ------------------------------------------------------
        for (std::size_t j = 0; j < dets.size(); ++j) {
            if (!det_used[j]) {
                tracks_.emplace_back(next_id_++, dets[j], now, cfg_);
            }
        }
    } else {
        for (auto& t : tracks_) {
            t.mark_missed();
        }
        for (const auto& d : dets) {
            tracks_.emplace_back(next_id_++, d, now, cfg_);
        }
    }

    // ---- 4. Death ----------------------------------------------------------
    const std::size_t before = tracks_.size();

    tracks_.erase(
        std::remove_if(tracks_.begin(), tracks_.end(),
                       [this](const Track& t) {
                           // A confirmed track gets the full grace period so it
                           // can survive an occlusion. A tentative one is
                           // deleted the moment it misses, because it was
                           // probably a false detection to begin with.
                           const int limit = t.confirmed() || t.state() == TrackState::Lost
                                                 ? cfg_.max_age_frames
                                                 : 1;
                           return t.time_since_update() > limit;
                       }),
        tracks_.end());

    if (tracks_.size() != before) {
        metrics::counter("track.deleted").inc(before - tracks_.size());
    }

    metrics::gauge("track.active").set(static_cast<double>(tracks_.size()));
    metrics::gauge("track.confirmed").set(static_cast<double>(confirmed_count()));
}

void Tracker::attach_poses(const std::vector<BBox>& pose_boxes,
                           const std::vector<Pose>& poses) {
    if (pose_boxes.empty() || tracks_.empty() ||
        pose_boxes.size() != poses.size()) {
        return;
    }

    std::vector<std::vector<double>> cost(
        tracks_.size(), std::vector<double>(pose_boxes.size(), kForbidden));

    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        const BBox tb = tracks_[i].box();
        for (std::size_t j = 0; j < pose_boxes.size(); ++j) {
            const float iou = tb.iou(pose_boxes[j]);
            // A looser threshold than detection matching: the pose model runs
            // at a different input resolution and draws slightly different
            // boxes around the same person.
            if (iou >= 0.20F) {
                cost[i][j] = 1.0 - static_cast<double>(iou);
            }
        }
    }

    const Assignment assign = solve_assignment(cost);

    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        const int j = assign.row_to_col[i];
        if (j < 0) {
            continue;
        }
        const auto jj = static_cast<std::size_t>(j);
        if (cost[i][jj] >= kForbidden) {
            continue;
        }
        tracks_[i].attach_pose(poses[jj]);
    }
}

std::vector<const Track*> Tracker::confirmed() const {
    std::vector<const Track*> out;
    out.reserve(tracks_.size());
    for (const auto& t : tracks_) {
        if (t.confirmed() || t.state() == TrackState::Lost) {
            out.push_back(&t);
        }
    }
    return out;
}

std::size_t Tracker::confirmed_count() const {
    return static_cast<std::size_t>(
        std::count_if(tracks_.begin(), tracks_.end(),
                      [](const Track& t) { return t.confirmed(); }));
}

double Tracker::closest_pair_distance_m() const {
    const std::vector<const Track*> live = confirmed();

    double best = 1e9;
    for (std::size_t i = 0; i < live.size(); ++i) {
        const auto gi = live[i]->ground();
        if (!gi) {
            continue;
        }
        for (std::size_t j = i + 1; j < live.size(); ++j) {
            const auto gj = live[j]->ground();
            if (!gj) {
                continue;
            }
            best = std::min(best, gi->distance_to(*gj));
        }
    }

    // With no calibration we cannot answer in metres. Returning a large value
    // means "not close", which makes the pose stage fall back to its
    // people-count trigger rather than firing on every frame.
    return best;
}

}  // namespace argus::track
