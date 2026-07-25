// ---------------------------------------------------------------------------
// argus/temporal/rule_engine.hpp
//
// The interpretable brain. Turns physical measurements into named signals.
//
// WHY THIS IS RULES AND NOT A NEURAL NETWORK — the design decision an
// interviewer will push hardest on, so here is the argument in full:
//
// The obvious approach is to download a violence-detection dataset, fine-tune a
// video classifier, and report an accuracy figure. That approach has four
// problems, all of which are disqualifying for a system meant to be installed
// somewhere real:
//
//   1. NO EXPLANATION. When it fires you get a number. You cannot tell an
//      operator *why*, cannot audit the decision after an incident, and cannot
//      answer "why did it miss the one that mattered?"
//   2. NO SITE TUNING. Every site is different — a loading bay is not a
//      hospital corridor. With rules you adjust one threshold. With a
//      black box you retrain, and you probably do not have the data.
//   3. NO TRANSFER. Public violence datasets are mostly hand-held phone footage
//      of staged fights. A ceiling-mounted CCTV camera at 12 fps looking down a
//      corridor is a different distribution, and models trained on the former
//      degrade badly on the latter.
//   4. NOT TESTABLE. You cannot unit-test a classifier. You can absolutely unit
//      test "a track moving at 4 m/s produces a Running signal", by
//      constructing a synthetic track that moves at exactly 4 m/s.
//
// So Argus computes physical quantities and applies stated thresholds. Every
// signal carries the number that produced it, so an alert reads:
//
//     RapidApproach  track 7 -> track 4,  closing 3.2 m/s,  gap now 1.1 m
//
// not
//
//     violence: 0.84
//
// This is deliberately the *baseline*, not the ceiling. A learned model is a
// legitimate future upgrade — but it should have to beat this baseline to earn
// its place, and having a baseline to compare against is what makes that
// comparison meaningful. That ordering is proper methodology, not a compromise.
// ---------------------------------------------------------------------------
#pragma once

#include <map>
#include <utility>
#include <vector>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"
#include "argus/temporal/kinematics.hpp"
#include "argus/track/tracker.hpp"

namespace argus::temporal {

/// Is a point inside a polygon?
///
/// Ray casting: fire a ray from the point in any fixed direction and count how
/// many polygon edges it crosses. Odd means inside, even means outside — think
/// of walking in from infinity and flipping between out/in at every wall.
///
/// O(n) in the vertex count, exact for simple polygons, and no library needed.
[[nodiscard]] bool point_in_polygon(PixelPoint p,
                                    const std::vector<PixelPoint>& polygon);

/// Is a zone active at this hour? Handles wrap-around windows like 22:00-06:00.
[[nodiscard]] bool zone_active_at_hour(const ZoneConfig& zone, int hour);

class RuleEngine {
public:
    explicit RuleEngine(RulesConfig cfg);

    /// Evaluate every rule against the current tracks.
    ///
    /// @param tracks confirmed tracks only
    /// @param zones  restricted areas for this camera
    /// @param now    current time (steady clock)
    /// @param hour   local hour, 0-23, for zone schedules
    [[nodiscard]] std::vector<Signal> evaluate(
        const std::vector<const track::Track*>& tracks,
        const std::vector<ZoneConfig>&          zones,
        TimePoint                               now,
        int                                     hour);

    /// Forget per-track state. Call when a stream reconnects.
    void reset();

    [[nodiscard]] const RulesConfig& config() const noexcept { return cfg_; }

private:
    /// Has this signal fired for this track recently? Stops a continuing
    /// condition — someone running for ten seconds — from emitting the same
    /// signal 120 times and swamping the fusion engine's evidence window.
    [[nodiscard]] bool in_refractory(TrackId id, SignalType type, TimePoint now) const;
    void mark_fired(TrackId id, SignalType type, TimePoint now);

    // --- Individual rules ---------------------------------------------------
    void rule_running    (const track::Track& t, TimePoint now, std::vector<Signal>& out);
    void rule_fall       (const track::Track& t, TimePoint now, std::vector<Signal>& out);
    void rule_loitering  (const track::Track& t, TimePoint now, std::vector<Signal>& out);
    void rule_erratic    (const track::Track& t, TimePoint now, std::vector<Signal>& out);
    void rule_zones      (const track::Track& t, const std::vector<ZoneConfig>& zones,
                          TimePoint now, int hour, std::vector<Signal>& out);

    void rule_approach   (const track::Track& a, const track::Track& b,
                          TimePoint now, std::vector<Signal>& out);
    void rule_tailgating (const track::Track& a, const track::Track& b,
                          TimePoint now, std::vector<Signal>& out);

    void rule_crowding   (const std::vector<const track::Track*>& tracks,
                          TimePoint now, std::vector<Signal>& out);

    RulesConfig cfg_;

    /// (track id, signal type) -> when it last fired.
    std::map<std::pair<TrackId, int>, TimePoint> last_fired_;

    /// Per-signal refractory period in seconds.
    static constexpr double kDefaultRefractoryS = 2.0;
    static constexpr double kFallRefractoryS    = 15.0;
    static constexpr double kLoiterRefractoryS  = 60.0;
};

}  // namespace argus::temporal
