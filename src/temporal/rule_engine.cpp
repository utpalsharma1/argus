#include "argus/temporal/rule_engine.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

namespace argus::temporal {
namespace {

constexpr const char* kMod = "rules";

std::string fmt1(double v) {
    std::ostringstream oss;
    oss.setf(std::ios::fixed);
    oss.precision(1);
    oss << v;
    return oss.str();
}

/// Map a measured value onto 0..1 given the threshold that triggers it.
/// At exactly the threshold this returns 0.5; well above it saturates near 1.
///
/// Using a smooth ramp rather than a hard 0/1 matters: it means a person at
/// 3.1 m/s and a person at 7 m/s do not contribute identically to the fused
/// score, so the system can distinguish "technically running" from "sprinting".
double ramp(double value, double threshold, double saturate_at) {
    if (value <= threshold) {
        return 0.0;
    }
    if (value >= saturate_at) {
        return 1.0;
    }
    return 0.5 + 0.5 * (value - threshold) / (saturate_at - threshold);
}

}  // namespace

// ---------------------------------------------------------------------------
// Geometry helpers
// ---------------------------------------------------------------------------
bool point_in_polygon(PixelPoint p, const std::vector<PixelPoint>& polygon) {
    if (polygon.size() < 3) {
        return false;
    }

    bool inside = false;
    const std::size_t n = polygon.size();

    // Standard ray casting. For each edge, check whether a horizontal ray from
    // p crosses it. The `(yi > p.y) != (yj > p.y)` test asks whether the edge
    // spans p's height; the second half computes where it crosses and compares
    // with p's x.
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const float xi = polygon[i].x;
        const float yi = polygon[i].y;
        const float xj = polygon[j].x;
        const float yj = polygon[j].y;

        const bool spans = (yi > p.y) != (yj > p.y);
        if (!spans) {
            continue;
        }

        const float denom = yj - yi;
        if (std::abs(denom) < 1e-9F) {
            continue;  // horizontal edge: cannot be crossed by a horizontal ray
        }

        const float x_cross = (xj - xi) * (p.y - yi) / denom + xi;
        if (p.x < x_cross) {
            inside = !inside;
        }
    }

    return inside;
}

bool zone_active_at_hour(const ZoneConfig& zone, int hour) {
    const int from = zone.active_from_hour;
    const int to   = zone.active_to_hour;

    if (from == to) {
        return true;              // degenerate: treat as always on
    }
    if (from < to) {
        return hour >= from && hour < to;
    }
    // Wraps midnight, e.g. 22 -> 6 means 22,23,0,1,...,5
    return hour >= from || hour < to;
}

// ---------------------------------------------------------------------------
// RuleEngine
// ---------------------------------------------------------------------------
RuleEngine::RuleEngine(RulesConfig cfg) : cfg_{std::move(cfg)} {}

void RuleEngine::reset() { last_fired_.clear(); }

bool RuleEngine::in_refractory(TrackId id, SignalType type, TimePoint now) const {
    const auto it = last_fired_.find({id, static_cast<int>(type)});
    if (it == last_fired_.end()) {
        return false;
    }

    double period = kDefaultRefractoryS;
    if (type == SignalType::Fall) {
        period = kFallRefractoryS;
    } else if (type == SignalType::Loitering) {
        period = kLoiterRefractoryS;
    }

    return ms_between(it->second, now) / 1000.0 < period;
}

void RuleEngine::mark_fired(TrackId id, SignalType type, TimePoint now) {
    last_fired_[{id, static_cast<int>(type)}] = now;
}

std::vector<Signal> RuleEngine::evaluate(
    const std::vector<const track::Track*>& tracks,
    const std::vector<ZoneConfig>&          zones,
    TimePoint                               now,
    int                                     hour) {
    metrics::ScopedTimer timer{metrics::histogram("temporal.evaluate")};

    std::vector<Signal> signals;

    // ---- Per-track rules ---------------------------------------------------
    for (const auto* t : tracks) {
        if (t->cls() != ObjectClass::Person) {
            continue;
        }
        rule_running(*t, now, signals);
        rule_fall(*t, now, signals);
        rule_loitering(*t, now, signals);
        rule_erratic(*t, now, signals);
        rule_zones(*t, zones, now, hour, signals);
    }

    // ---- Pairwise rules ----------------------------------------------------
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (tracks[i]->cls() != ObjectClass::Person) {
            continue;
        }
        for (std::size_t j = i + 1; j < tracks.size(); ++j) {
            if (tracks[j]->cls() != ObjectClass::Person) {
                continue;
            }
            rule_approach(*tracks[i], *tracks[j], now, signals);
            rule_tailgating(*tracks[i], *tracks[j], now, signals);
        }
    }

    // ---- Group rules -------------------------------------------------------
    rule_crowding(tracks, now, signals);

    // Housekeeping: forget refractory entries for tracks that no longer exist,
    // or the map grows without bound over a long run.
    if (last_fired_.size() > 4096) {
        for (auto it = last_fired_.begin(); it != last_fired_.end();) {
            if (ms_between(it->second, now) / 1000.0 > 300.0) {
                it = last_fired_.erase(it);
            } else {
                ++it;
            }
        }
    }

    if (!signals.empty()) {
        metrics::counter("temporal.signals").inc(signals.size());
    }
    return signals;
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
void RuleEngine::rule_running(const track::Track& t, TimePoint now,
                              std::vector<Signal>& out) {
    if (!cfg_.running_enabled ||
        in_refractory(t.id(), SignalType::Running, now)) {
        return;
    }

    if (!sustained_speed_above(t, cfg_.running_speed_mps, cfg_.running_sustain_s)) {
        return;
    }

    const double speed = t.speed_mps();

    Signal s;
    s.type     = SignalType::Running;
    s.subject  = t.id();
    s.at       = now;
    // Saturate at sprinting pace (~7 m/s), so a jogger and a sprinter are
    // distinguishable in the fused score.
    s.strength = static_cast<float>(ramp(speed, cfg_.running_speed_mps, 7.0));
    s.detail   = "moving at " + fmt1(speed) + " m/s";

    out.push_back(std::move(s));
    mark_fired(t.id(), SignalType::Running, now);
}

// ---------------------------------------------------------------------------
// Fall
// ---------------------------------------------------------------------------
void RuleEngine::rule_fall(const track::Track& t, TimePoint now,
                           std::vector<Signal>& out) {
    if (!cfg_.fall_enabled || in_refractory(t.id(), SignalType::Fall, now)) {
        return;
    }

    const FallEvidence ev =
        detect_fall(t, cfg_.fall_window_s, cfg_.fall_stillness_speed_mps);
    if (!ev.valid) {
        return;
    }

    // All three components are required. Requiring the conjunction is what
    // stops this firing on people sitting down (slow), crouching (no shape
    // change), or picking something up (no stillness afterwards).
    const bool dropped = ev.vertical_drop_m >= cfg_.fall_drop_m &&
                         ev.drop_duration_s <= cfg_.fall_window_s;
    const bool still   = ev.stillness_s >= cfg_.fall_stillness_s;

    if (!dropped || !still) {
        return;
    }

    const double conf = ev.confidence(cfg_.fall_drop_m, cfg_.fall_stillness_s);
    if (conf < 0.4) {
        return;
    }

    Signal s;
    s.type     = SignalType::Fall;
    s.subject  = t.id();
    s.at       = now;
    s.strength = static_cast<float>(conf);
    s.detail   = "dropped " + fmt1(ev.vertical_drop_m) + " m in " +
                 fmt1(ev.drop_duration_s) + " s, motionless " +
                 fmt1(ev.stillness_s) + " s";
    if (ev.torso_angle_deg >= 0.0) {
        s.detail += ", torso " + fmt1(ev.torso_angle_deg) + " deg from horizontal";
    }

    out.push_back(std::move(s));
    mark_fired(t.id(), SignalType::Fall, now);

    LOG_INFO(kMod, "FALL track " << t.id() << ": " << out.back().detail);
}

// ---------------------------------------------------------------------------
// Loitering
// ---------------------------------------------------------------------------
void RuleEngine::rule_loitering(const track::Track& t, TimePoint now,
                                std::vector<Signal>& out) {
    if (!cfg_.loiter_enabled ||
        in_refractory(t.id(), SignalType::Loitering, now)) {
        return;
    }

    const double lifetime = t.lifetime_s(now);
    if (lifetime < cfg_.loiter_duration_s) {
        return;
    }

    const auto radius = containment_radius_m(t, cfg_.loiter_duration_s);
    if (!radius || *radius > cfg_.loiter_radius_m) {
        return;
    }

    Signal s;
    s.type     = SignalType::Loitering;
    s.subject  = t.id();
    s.at       = now;
    // Longer loitering is more notable, saturating at four times the threshold.
    s.strength = static_cast<float>(
        ramp(lifetime, cfg_.loiter_duration_s, cfg_.loiter_duration_s * 4.0));
    s.detail = "stayed within " + fmt1(*radius) + " m for " +
               fmt1(lifetime) + " s";

    out.push_back(std::move(s));
    mark_fired(t.id(), SignalType::Loitering, now);
}

// ---------------------------------------------------------------------------
// Erratic motion
// ---------------------------------------------------------------------------
void RuleEngine::rule_erratic(const track::Track& t, TimePoint now,
                              std::vector<Signal>& out) {
    if (!cfg_.erratic_enabled ||
        in_refractory(t.id(), SignalType::ErraticMotion, now)) {
        return;
    }

    const ErraticEvidence ev = detect_erratic_motion(t, cfg_.erratic_window_s);
    if (!ev.valid) {
        return;
    }

    // Both conditions required. Speed alone is a wave or a throw; reversals
    // alone could be slow fidgeting. Fast AND repeatedly reversing is a
    // struggle.
    if (ev.max_limb_speed_mps < cfg_.erratic_limb_speed_mps ||
        ev.direction_reversals < cfg_.erratic_min_reversals) {
        return;
    }

    Signal s;
    s.type     = SignalType::ErraticMotion;
    s.subject  = t.id();
    s.at       = now;
    s.strength = static_cast<float>(
        ramp(ev.max_limb_speed_mps, cfg_.erratic_limb_speed_mps,
             cfg_.erratic_limb_speed_mps * 2.5));
    s.detail = "limb speed " + fmt1(ev.max_limb_speed_mps) + " m/s with " +
               std::to_string(ev.direction_reversals) + " direction changes";

    out.push_back(std::move(s));
    mark_fired(t.id(), SignalType::ErraticMotion, now);
}

// ---------------------------------------------------------------------------
// Zones
// ---------------------------------------------------------------------------
void RuleEngine::rule_zones(const track::Track& t,
                            const std::vector<ZoneConfig>& zones, TimePoint now,
                            int hour, std::vector<Signal>& out) {
    if (zones.empty() || in_refractory(t.id(), SignalType::ZoneIntrusion, now)) {
        return;
    }

    // Test the FEET point, not the box centre. The centre sits at torso height
    // and floats in mid-air; a person standing just outside a zone boundary can
    // easily have their centre inside it, or vice versa. Feet are where the
    // person actually is.
    const PixelPoint feet = t.feet();

    for (const auto& z : zones) {
        if (!zone_active_at_hour(z, hour)) {
            continue;
        }
        if (!point_in_polygon(feet, z.polygon)) {
            continue;
        }

        Signal s;
        s.type     = SignalType::ZoneIntrusion;
        s.subject  = t.id();
        s.at       = now;
        s.strength = 1.0F;
        s.detail   = "in zone '" + z.name + "'";

        out.push_back(std::move(s));
        mark_fired(t.id(), SignalType::ZoneIntrusion, now);
        return;  // one zone signal per track per evaluation is enough
    }
}

// ---------------------------------------------------------------------------
// Rapid approach
// ---------------------------------------------------------------------------
void RuleEngine::rule_approach(const track::Track& a, const track::Track& b,
                               TimePoint now, std::vector<Signal>& out) {
    if (!cfg_.approach_enabled) {
        return;
    }

    // Both directions share one refractory slot, keyed on the mover.
    const ApproachInfo info = approach_between(a, b, 2.0);
    if (!info.valid) {
        return;
    }

    if (info.current_distance_m > cfg_.approach_trigger_distance_m) {
        return;
    }
    if (info.closing_speed_mps < cfg_.approach_closing_speed_mps) {
        return;
    }
    if (info.distance_closed_m < cfg_.approach_min_closing_m) {
        return;
    }

    // Attribute the approach to whichever of the two is actually moving. Two
    // people walking towards each other is mutual; one person charging a
    // stationary one is not, and the difference matters for the summary text.
    const track::Track& mover =
        (a.speed_mps() >= b.speed_mps()) ? a : b;
    const track::Track& target =
        (a.speed_mps() >= b.speed_mps()) ? b : a;

    if (in_refractory(mover.id(), SignalType::RapidApproach, now)) {
        return;
    }

    Signal s;
    s.type     = SignalType::RapidApproach;
    s.subject  = mover.id();
    s.object   = target.id();
    s.at       = now;
    s.strength = static_cast<float>(
        ramp(info.closing_speed_mps, cfg_.approach_closing_speed_mps, 5.0));
    s.detail = "closing at " + fmt1(info.closing_speed_mps) + " m/s, gap now " +
               fmt1(info.current_distance_m) + " m (closed " +
               fmt1(info.distance_closed_m) + " m)";

    out.push_back(std::move(s));
    mark_fired(mover.id(), SignalType::RapidApproach, now);
}

// ---------------------------------------------------------------------------
// Tailgating
// ---------------------------------------------------------------------------
void RuleEngine::rule_tailgating(const track::Track& a, const track::Track& b,
                                 TimePoint now, std::vector<Signal>& out) {
    if (!cfg_.tailgate_enabled) {
        return;
    }

    const auto ga = a.ground();
    const auto gb = b.ground();
    if (!ga || !gb) {
        return;
    }

    const double gap = ga->distance_to(*gb);
    if (gap > cfg_.tailgate_distance_m) {
        return;
    }

    // Both must be moving, and moving together. Two people standing next to
    // each other chatting are close but not tailgating.
    if (a.speed_mps() < 0.5 || b.speed_mps() < 0.5) {
        return;
    }

    const double both_alive = std::min(a.lifetime_s(now), b.lifetime_s(now));
    if (both_alive < cfg_.tailgate_duration_s) {
        return;
    }

    const track::Track& follower = (a.lifetime_s(now) < b.lifetime_s(now)) ? a : b;
    const track::Track& leader   = (a.lifetime_s(now) < b.lifetime_s(now)) ? b : a;

    if (in_refractory(follower.id(), SignalType::Tailgating, now)) {
        return;
    }

    Signal s;
    s.type     = SignalType::Tailgating;
    s.subject  = follower.id();
    s.object   = leader.id();
    s.at       = now;
    s.strength = 0.6F;
    s.detail   = "following " + fmt1(gap) + " m behind for " +
                 fmt1(both_alive) + " s";

    out.push_back(std::move(s));
    mark_fired(follower.id(), SignalType::Tailgating, now);
}

// ---------------------------------------------------------------------------
// Crowding
// ---------------------------------------------------------------------------
void RuleEngine::rule_crowding(const std::vector<const track::Track*>& tracks,
                               TimePoint now, std::vector<Signal>& out) {
    if (!cfg_.crowd_enabled ||
        static_cast<int>(tracks.size()) < cfg_.crowd_min_people) {
        return;
    }

    // For each person, count how many others are within the crowd radius. If
    // any cluster is large enough, that is a convergence.
    for (const auto* centre : tracks) {
        if (centre->cls() != ObjectClass::Person) {
            continue;
        }
        const auto gc = centre->ground();
        if (!gc) {
            continue;
        }

        int nearby = 1;  // count self
        for (const auto* other : tracks) {
            if (other == centre || other->cls() != ObjectClass::Person) {
                continue;
            }
            const auto go = other->ground();
            if (go && gc->distance_to(*go) <= cfg_.crowd_radius_m) {
                ++nearby;
            }
        }

        if (nearby >= cfg_.crowd_min_people &&
            !in_refractory(centre->id(), SignalType::Crowding, now)) {
            Signal s;
            s.type     = SignalType::Crowding;
            s.subject  = centre->id();
            s.at       = now;
            s.strength = static_cast<float>(
                ramp(nearby, cfg_.crowd_min_people - 1,
                     cfg_.crowd_min_people * 2));
            s.detail = std::to_string(nearby) + " people within " +
                       fmt1(cfg_.crowd_radius_m) + " m";

            out.push_back(std::move(s));
            mark_fired(centre->id(), SignalType::Crowding, now);
            return;  // one crowding signal per frame is sufficient
        }
    }
}

}  // namespace argus::temporal
