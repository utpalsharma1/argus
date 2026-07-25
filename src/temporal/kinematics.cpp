#include "argus/temporal/kinematics.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace argus::temporal {
namespace {

// M_PI is a POSIX extension, not standard C++, and disappears under -std=c++20
// on some standard libraries. Defining it ourselves is one line and removes the
// portability question entirely.
constexpr double kPi = 3.14159265358979323846;

/// Indices into the history that fall within the last `window_s` seconds.
/// Returns [begin, end) as indices into t.history().
std::pair<std::size_t, std::size_t> window_range(const Track& t, double window_s) {
    const auto& h = t.history();
    if (h.empty()) {
        return {0, 0};
    }
    const TimePoint now = h.back().at;

    std::size_t begin = h.size();
    for (std::size_t i = h.size(); i-- > 0;) {
        if (ms_between(h[i].at, now) / 1000.0 > window_s) {
            break;
        }
        begin = i;
    }
    return {begin, h.size()};
}

/// Midpoint of two keypoints, or nullopt if either is unreliable.
std::optional<PixelPoint> midpoint(const Pose& p, KP a, KP b, float min_score) {
    const Keypoint& ka = p.at(a);
    const Keypoint& kb = p.at(b);
    if (ka.score < min_score || kb.score < min_score) {
        return std::nullopt;
    }
    return PixelPoint{(ka.x + kb.x) * 0.5F, (ka.y + kb.y) * 0.5F};
}

}  // namespace

// ---------------------------------------------------------------------------
// Speed and displacement
// ---------------------------------------------------------------------------
std::optional<double> mean_speed_mps(const Track& t, double window_s) {
    const auto& h = t.history();
    const auto [begin, end] = window_range(t, window_s);
    if (end - begin < 2) {
        return std::nullopt;
    }

    double sum = 0.0;
    std::size_t n = 0;
    for (std::size_t i = begin; i < end; ++i) {
        if (h[i].speed_mps > 0.0) {
            sum += h[i].speed_mps;
            ++n;
        }
    }
    if (n == 0) {
        return std::nullopt;
    }
    return sum / static_cast<double>(n);
}

bool sustained_speed_above(const Track& t, double threshold_mps, double sustain_s) {
    const auto& h = t.history();
    if (h.size() < 2) {
        return false;
    }

    // Walk backwards from the newest sample while the speed stays above the
    // threshold, and see how far back we get before it dips.
    const TimePoint now = h.back().at;
    double held_s = 0.0;

    for (std::size_t i = h.size(); i-- > 0;) {
        if (h[i].speed_mps < threshold_mps) {
            break;
        }
        held_s = ms_between(h[i].at, now) / 1000.0;
    }

    return held_s >= sustain_s;
}

std::optional<double> containment_radius_m(const Track& t, double window_s) {
    const auto& h = t.history();
    const auto [begin, end] = window_range(t, window_s);
    if (end - begin < 2) {
        return std::nullopt;
    }

    // Centroid of every ground position in the window, then the furthest
    // distance from it. Cheaper than a true minimum enclosing circle and
    // adequate — we only need to know "did they stay in a small area".
    double cx = 0.0;
    double cy = 0.0;
    std::size_t n = 0;
    for (std::size_t i = begin; i < end; ++i) {
        if (h[i].ground) {
            cx += h[i].ground->x;
            cy += h[i].ground->y;
            ++n;
        }
    }
    if (n < 2) {
        return std::nullopt;
    }
    cx /= static_cast<double>(n);
    cy /= static_cast<double>(n);

    double max_r = 0.0;
    for (std::size_t i = begin; i < end; ++i) {
        if (h[i].ground) {
            const double dx = h[i].ground->x - cx;
            const double dy = h[i].ground->y - cy;
            max_r = std::max(max_r, std::sqrt(dx * dx + dy * dy));
        }
    }
    return max_r;
}

std::optional<double> net_displacement_m(const Track& t, double window_s) {
    const auto& h = t.history();
    const auto [begin, end] = window_range(t, window_s);
    if (end - begin < 2) {
        return std::nullopt;
    }

    std::optional<GroundPoint> first;
    for (std::size_t i = begin; i < end; ++i) {
        if (h[i].ground) {
            first = h[i].ground;
            break;
        }
    }
    if (!first || !h.back().ground) {
        return std::nullopt;
    }
    return first->distance_to(*h.back().ground);
}

// ---------------------------------------------------------------------------
// Interaction
// ---------------------------------------------------------------------------
ApproachInfo approach_between(const Track& a, const Track& b, double window_s) {
    ApproachInfo info;

    const auto ga_now = a.ground();
    const auto gb_now = b.ground();
    if (!ga_now || !gb_now) {
        return info;
    }

    info.current_distance_m = ga_now->distance_to(*gb_now);

    // Find where each was at the start of the window. The two tracks are not
    // sampled at identical instants, so we take the oldest observation inside
    // the window for each and use the shorter of the two elapsed times as the
    // interval — using mismatched intervals would inflate the closing speed.
    const auto& ha = a.history();
    const auto& hb = b.history();
    if (ha.size() < 2 || hb.size() < 2) {
        return info;
    }

    const TimePoint now = std::max(ha.back().at, hb.back().at);

    auto oldest_in_window = [&](const std::deque<track::Observation>& h)
        -> std::optional<std::pair<GroundPoint, TimePoint>> {
        for (const auto& obs : h) {
            if (ms_between(obs.at, now) / 1000.0 <= window_s && obs.ground) {
                return std::make_pair(*obs.ground, obs.at);
            }
        }
        return std::nullopt;
    };

    const auto pa = oldest_in_window(ha);
    const auto pb = oldest_in_window(hb);
    if (!pa || !pb) {
        return info;
    }

    const double elapsed_s =
        std::min(ms_between(pa->second, now), ms_between(pb->second, now)) / 1000.0;
    if (elapsed_s < 0.1) {
        return info;  // too short an interval to divide by meaningfully
    }

    const double then_distance = pa->first.distance_to(pb->first);

    info.distance_closed_m = then_distance - info.current_distance_m;
    info.closing_speed_mps = info.distance_closed_m / elapsed_s;
    info.valid             = true;

    return info;
}

// ---------------------------------------------------------------------------
// Group convergence
// ---------------------------------------------------------------------------
ConvergenceInfo detect_convergence(const std::vector<const Track*>& group,
                                   double window_s) {
    ConvergenceInfo info;
    if (group.size() < 2) {
        return info;
    }

    struct Pair {
        GroundPoint now;
        GroundPoint before;
    };

    std::vector<Pair> pts;
    pts.reserve(group.size());

    for (const auto* t : group) {
        const auto g_now = t->ground();
        if (!g_now) {
            continue;
        }

        const auto& h = t->history();
        if (h.empty()) {
            continue;
        }
        const TimePoint now = h.back().at;

        // Oldest observation still inside the window. A track that has not
        // existed that long is skipped rather than guessed at — a person who
        // just walked into frame has no "before" to compare against.
        std::optional<GroundPoint> g_before;
        for (const auto& obs : h) {
            if (ms_between(obs.at, now) / 1000.0 <= window_s && obs.ground) {
                g_before = obs.ground;
                break;
            }
        }
        if (!g_before) {
            continue;
        }

        pts.push_back(Pair{*g_now, *g_before});
    }

    if (pts.size() < 2) {
        return info;
    }

    info.people = static_cast<int>(pts.size());

    auto centroid = [](const std::vector<Pair>& v, bool use_now) {
        GroundPoint c{0.0, 0.0};
        for (const auto& p : v) {
            const GroundPoint& g = use_now ? p.now : p.before;
            c.x += g.x;
            c.y += g.y;
        }
        c.x /= static_cast<double>(v.size());
        c.y /= static_cast<double>(v.size());
        return c;
    };

    const GroundPoint c_now    = centroid(pts, true);
    const GroundPoint c_before = centroid(pts, false);

    // The group's "spread": mean distance from its own centre. Using the
    // centroid rather than every pairwise distance keeps this linear in the
    // number of people, and gives a number that reads well in an alert —
    // "the group tightened from 6.2 m to 1.8 m" is a sentence a guard
    // understands.
    double spread_now    = 0.0;
    double spread_before = 0.0;
    for (const auto& p : pts) {
        spread_now    += p.now.distance_to(c_now);
        spread_before += p.before.distance_to(c_before);
    }
    spread_now    /= static_cast<double>(pts.size());
    spread_before /= static_cast<double>(pts.size());

    info.spread_now_m    = spread_now;
    info.spread_before_m = spread_before;
    info.shrink_m        = spread_before - spread_now;

    // Average inward speed. A group milling about at random averages near zero
    // however dense it is; a group closing on one point does not.
    if (window_s > 0.05) {
        info.mean_inward_speed_mps = info.shrink_m / window_s;
    }

    info.valid = true;
    return info;
}

// ---------------------------------------------------------------------------
// Falls
// ---------------------------------------------------------------------------
double FallEvidence::confidence(double required_drop_m,
                                double required_stillness_s) const {
    if (!valid) {
        return 0.0;
    }

    // Each component contributes independently, then they are combined. Written
    // out explicitly rather than as a tuned formula so that when an alert fires
    // we can say exactly which part of the evidence carried it.
    const double drop_score =
        std::clamp(vertical_drop_m / std::max(0.1, required_drop_m), 0.0, 1.0);

    // Aspect ratio going from tall (h > w) to wide (w > h) is the clearest
    // camera-independent sign of a body going horizontal.
    const double shape_score = std::clamp(aspect_ratio_change / 1.5, 0.0, 1.0);

    const double still_score =
        std::clamp(stillness_s / std::max(0.1, required_stillness_s), 0.0, 1.0);

    // Torso angle, when a reliable pose is available, is the strongest single
    // indicator — but it is optional, because pose does not run on every frame.
    double pose_score = 0.0;
    double pose_weight = 0.0;
    if (torso_angle_deg >= 0.0) {
        // 90 degrees upright -> 0; 0 degrees flat -> 1
        pose_score  = std::clamp((90.0 - torso_angle_deg) / 60.0, 0.0, 1.0);
        pose_weight = 0.30;
    }

    const double base_weight = 1.0 - pose_weight;
    const double base = 0.40 * drop_score + 0.30 * shape_score + 0.30 * still_score;

    return std::clamp(base * base_weight + pose_score * pose_weight, 0.0, 1.0);
}

FallEvidence detect_fall(const Track& t, double window_s,
                         double stillness_speed_mps) {
    FallEvidence ev;

    const auto& h = t.history();
    const auto [begin, end] = window_range(t, window_s * 4.0);  // need pre-fall context
    if (end - begin < 4) {
        return ev;
    }

    const TimePoint now = h.back().at;

    // ---- 1. The steepest drop in the window --------------------------------
    // Vertical position is the box's bottom edge in image space, converted to a
    // world distance using the local scale. Note this measures how far the body
    // centre descended, not literal height above the floor — a single camera
    // cannot see the third dimension. That is a real limitation and we state it
    // rather than paper over it.
    double best_drop_m  = 0.0;
    double best_drop_dt = 0.0;

    for (std::size_t i = begin; i + 1 < end; ++i) {
        for (std::size_t j = i + 1; j < end; ++j) {
            const double dt = ms_between(h[i].at, h[j].at) / 1000.0;
            if (dt > window_s) {
                break;
            }
            if (dt < 0.05) {
                continue;
            }

            // Downward in image space = increasing y.
            const double drop_px =
                static_cast<double>(h[j].box.center().y - h[i].box.center().y);
            if (drop_px <= 0.0) {
                continue;
            }

            // Convert using the person's own height as the ruler. A 1.7 m
            // person spanning 200 px means one pixel is 8.5 mm.
            const double px_per_m = static_cast<double>(h[i].box.h) / 1.70;
            if (px_per_m <= 1.0) {
                continue;
            }
            const double drop_m = drop_px / px_per_m;

            if (drop_m > best_drop_m) {
                best_drop_m  = drop_m;
                best_drop_dt = dt;
            }
        }
    }

    ev.vertical_drop_m = best_drop_m;
    ev.drop_duration_s = best_drop_dt;

    // ---- 2. Shape change ---------------------------------------------------
    // Aspect ratio = width / height. Standing is around 0.4; lying down is
    // above 1.5. The change over the window is what we care about.
    double min_ar = 1e9;
    double max_ar = 0.0;
    for (std::size_t i = begin; i < end; ++i) {
        if (h[i].box.h > 1.0F) {
            const double ar = static_cast<double>(h[i].box.w) /
                              static_cast<double>(h[i].box.h);
            min_ar = std::min(min_ar, ar);
            max_ar = std::max(max_ar, ar);
        }
    }
    ev.aspect_ratio_change = (min_ar < 1e8) ? (max_ar - min_ar) : 0.0;

    // ---- 3. Stillness since ------------------------------------------------
    double still_s = 0.0;
    for (std::size_t i = h.size(); i-- > 0;) {
        if (h[i].speed_mps > stillness_speed_mps) {
            break;
        }
        still_s = ms_between(h[i].at, now) / 1000.0;
    }
    ev.stillness_s = still_s;

    // ---- 4. Torso angle from pose, when available --------------------------
    if (h.back().has_pose) {
        const auto angle = torso_angle_deg(h.back().pose, 0.3F);
        if (angle) {
            ev.torso_angle_deg = *angle;
        }
    }

    ev.valid = true;
    return ev;
}

// ---------------------------------------------------------------------------
// Erratic motion
// ---------------------------------------------------------------------------
ErraticEvidence detect_erratic_motion(const Track& t, double window_s) {
    ErraticEvidence ev;

    const auto& h = t.history();
    const auto [begin, end] = window_range(t, window_s);
    if (end - begin < 3) {
        return ev;
    }

    // Collect wrist positions from every observation in the window that has a
    // usable pose.
    struct Sample {
        TimePoint at;
        PixelPoint left;
        PixelPoint right;
        float scale_px_per_m;
    };

    std::vector<Sample> samples;
    for (std::size_t i = begin; i < end; ++i) {
        if (!h[i].has_pose) {
            continue;
        }
        const Pose& p = h[i].pose;
        const Keypoint& lw = p.at(KP::LeftWrist);
        const Keypoint& rw = p.at(KP::RightWrist);
        if (lw.score < 0.3F || rw.score < 0.3F || h[i].box.h < 1.0F) {
            continue;
        }
        samples.push_back(Sample{h[i].at,
                                 PixelPoint{lw.x, lw.y},
                                 PixelPoint{rw.x, rw.y},
                                 h[i].box.h / 1.70F});
    }

    if (samples.size() < 3) {
        return ev;
    }

    double sum_speed = 0.0;
    std::size_t speed_n = 0;

    // Direction reversals: sign changes in the horizontal component of wrist
    // velocity. A wave is one smooth arc and produces few; a struggle or a
    // flurry of strikes produces many. This is what separates them, and a raw
    // speed threshold alone cannot.
    int reversals = 0;
    double prev_dx = 0.0;

    for (std::size_t i = 1; i < samples.size(); ++i) {
        const double dt = ms_between(samples[i - 1].at, samples[i].at) / 1000.0;
        if (dt < 0.01) {
            continue;
        }

        const double px_per_m = static_cast<double>(samples[i].scale_px_per_m);
        if (px_per_m <= 1.0) {
            continue;
        }

        auto limb_speed = [&](PixelPoint a, PixelPoint b) {
            const double dx = static_cast<double>(b.x - a.x);
            const double dy = static_cast<double>(b.y - a.y);
            return (std::sqrt(dx * dx + dy * dy) / px_per_m) / dt;
        };

        const double sl = limb_speed(samples[i - 1].left,  samples[i].left);
        const double sr = limb_speed(samples[i - 1].right, samples[i].right);
        const double s  = std::max(sl, sr);

        ev.max_limb_speed_mps = std::max(ev.max_limb_speed_mps, s);
        sum_speed += s;
        ++speed_n;

        const double dx = static_cast<double>(samples[i].right.x -
                                              samples[i - 1].right.x);
        if (i > 1 && prev_dx * dx < 0.0 && std::abs(dx) > 2.0) {
            ++reversals;
        }
        prev_dx = dx;
    }

    ev.direction_reversals = reversals;
    ev.mean_limb_speed_mps =
        speed_n > 0 ? sum_speed / static_cast<double>(speed_n) : 0.0;
    ev.valid = speed_n > 0;

    return ev;
}

// ---------------------------------------------------------------------------
// Pose geometry
// ---------------------------------------------------------------------------
std::optional<double> torso_angle_deg(const Pose& pose, float min_keypoint_score) {
    const auto shoulders =
        midpoint(pose, KP::LeftShoulder, KP::RightShoulder, min_keypoint_score);
    const auto hips = midpoint(pose, KP::LeftHip, KP::RightHip, min_keypoint_score);

    if (!shoulders || !hips) {
        return std::nullopt;
    }

    const double dx = static_cast<double>(hips->x - shoulders->x);
    const double dy = static_cast<double>(hips->y - shoulders->y);

    const double len = std::sqrt(dx * dx + dy * dy);
    if (len < 5.0) {
        return std::nullopt;  // degenerate: keypoints on top of each other
    }

    // atan2(|dy|, |dx|) gives the angle from horizontal. Upright means the
    // torso is mostly vertical in the image, so |dy| dominates and the angle
    // approaches 90 degrees.
    const double radians = std::atan2(std::abs(dy), std::abs(dx));
    return radians * 180.0 / kPi;
}

bool pose_is_reliable(const Pose& pose, float min_keypoint_score) {
    // Require the structural landmarks — shoulders and hips — since everything
    // we compute from a pose is anchored on the torso. Missing wrists are
    // survivable; a missing torso is not.
    static constexpr KP kRequired[] = {KP::LeftShoulder, KP::RightShoulder,
                                       KP::LeftHip, KP::RightHip};
    int good = 0;
    for (const KP k : kRequired) {
        if (pose.at(k).score >= min_keypoint_score) {
            ++good;
        }
    }
    return good >= 3;
}

}  // namespace argus::temporal
