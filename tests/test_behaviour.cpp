// ---------------------------------------------------------------------------
// Behavioural tests: does the system make the right DECISIONS?
//
// These are the tests that matter most, because they check the claims the
// project actually makes — that it does not flicker, that it tracks people
// through occlusion, that several weak clues combine into a strong one, and
// that it stays quiet when it should.
//
// Every one of them is possible only because the decision logic is explicit
// rules over physical measurements. You cannot write "assert the classifier
// does not flicker" against a black box.
// ---------------------------------------------------------------------------
#include "test_framework.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

#include "argus/core/config.hpp"
#include "argus/fusion/fusion_engine.hpp"
#include "argus/geometry/ground_plane.hpp"
#include "argus/track/kalman.hpp"
#include "argus/track/tracker.hpp"

using namespace argus;

namespace {

/// Build a signal of a given type and strength.
Signal make_signal(SignalType type, float strength, TimePoint at) {
    Signal s;
    s.type     = type;
    s.strength = strength;
    s.at       = at;
    return s;
}

TimePoint plus_ms(TimePoint base, int ms) {
    return base + std::chrono::milliseconds{ms};
}

fusion::SceneContext daytime_busy() {
    fusion::SceneContext c;
    c.people_in_frame = 10;
    c.local_hour      = 14;
    return c;
}

fusion::SceneContext night_isolated() {
    fusion::SceneContext c;
    c.people_in_frame = 2;
    c.local_hour      = 23;
    return c;
}

}  // namespace

// ---------------------------------------------------------------------------
// Fusion: evidence combination
// ---------------------------------------------------------------------------
TEST("fusion: a single weak signal does not fire") {
    FusionConfig cfg;
    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();
    const auto alert = engine.update(
        {make_signal(SignalType::Running, 0.5F, t0)}, daytime_busy(), t0);

    CHECK(!alert.has_value());
    CHECK_LT(engine.score(), cfg.raise_threshold);
}

TEST("fusion: several weak signals combine into a strong one") {
    // The detective principle, tested. No single clue is enough; together they
    // are. This is the core claim of the fusion layer.
    FusionConfig cfg;
    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();

    const float one = [&] {
        fusion::FusionEngine e{cfg, 0};
        (void)e.update({make_signal(SignalType::Running, 0.8F, t0)},
                       night_isolated(), t0);
        return e.score();
    }();

    const auto alert = engine.update(
        {make_signal(SignalType::Running, 0.8F, t0),
         make_signal(SignalType::RapidApproach, 0.8F, t0),
         make_signal(SignalType::AudioScream, 0.8F, t0)},
        night_isolated(), t0);
    (void)alert;

    CHECK_GT(engine.score(), one);
    CHECK_GT(engine.score(), cfg.raise_threshold);
}

TEST("fusion: score is bounded at 1 no matter how much evidence arrives") {
    // Noisy-OR guarantees this. Naive addition would not, and a busy scene
    // would saturate the score purely by volume.
    FusionConfig cfg;
    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();
    std::vector<Signal> many;
    for (int i = 0; i < 50; ++i) {
        many.push_back(make_signal(SignalType::Fall, 1.0F, t0));
    }

    (void)engine.update(many, night_isolated(), t0);
    CHECK(engine.score() <= 1.0F);
}

TEST("fusion: evidence decays with time") {
    FusionConfig cfg;
    cfg.evidence_half_life_s = 2.0;
    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();
    (void)engine.update({make_signal(SignalType::Fall, 1.0F, t0)},
                        daytime_busy(), t0);
    const float immediate = engine.score();

    // Six seconds later — three half-lives — with no new evidence.
    (void)engine.update({}, daytime_busy(), plus_ms(t0, 6000));
    const float later = engine.score();

    CHECK_LT(later, immediate * 0.4F);
}

TEST("fusion: night and isolation raise the score for identical evidence") {
    FusionConfig cfg;

    const TimePoint t0 = Clock::now();
    const auto sig = make_signal(SignalType::RapidApproach, 0.7F, t0);

    fusion::FusionEngine day{cfg, 0};
    (void)day.update({sig}, daytime_busy(), t0);

    fusion::FusionEngine night{cfg, 0};
    (void)night.update({sig}, night_isolated(), t0);

    // Exactly the same behaviour, different context, different conclusion.
    CHECK_GT(night.score(), day.score());
}

// ---------------------------------------------------------------------------
// Fusion: hysteresis — the anti-flicker guarantee
// ---------------------------------------------------------------------------
TEST("fusion: does not fire on a single-frame spike") {
    // The sustain requirement. A momentary spike from one bad detection must
    // die before it becomes a notification.
    FusionConfig cfg;
    cfg.raise_sustain_s = 0.5;
    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();

    // A big spike...
    auto alert = engine.update(
        {make_signal(SignalType::Fall, 1.0F, t0)}, night_isolated(), t0);
    CHECK(!alert.has_value());          // Rising, not yet Active
    CHECK_EQ(std::string{fusion::to_string(engine.state())}, std::string{"rising"});

    // ...that evaporates before the sustain period elapses.
    cfg.evidence_half_life_s = 0.1;
    fusion::FusionEngine fast{cfg, 0};
    (void)fast.update({make_signal(SignalType::Fall, 1.0F, t0)},
                      night_isolated(), t0);
    alert = fast.update({}, night_isolated(), plus_ms(t0, 400));

    CHECK(!alert.has_value());
    CHECK_EQ(std::string{fusion::to_string(fast.state())}, std::string{"idle"});
}

TEST("fusion: sustained evidence does fire") {
    FusionConfig cfg;
    cfg.raise_sustain_s = 0.5;
    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();

    (void)engine.update({make_signal(SignalType::Fall, 1.0F, t0),
                         make_signal(SignalType::AudioScream, 0.9F, t0)},
                        night_isolated(), t0);

    // Keep the evidence alive past the sustain period.
    auto alert = engine.update({make_signal(SignalType::Fall, 1.0F, t0)},
                               night_isolated(), plus_ms(t0, 600));

    CHECK(alert.has_value());
    CHECK_EQ(std::string{fusion::to_string(engine.state())}, std::string{"active"});
    CHECK(!alert->evidence.empty());
    CHECK(!alert->summary.empty());
}

TEST("fusion: alert does not chatter when the score hovers at the threshold") {
    // THE headline test of the whole fusion design.
    //
    // A score oscillating around the raise threshold is the classic way alarm
    // systems become unusable: they fire, clear, fire, clear, and after the
    // third notification the operator mutes them for the night. The deadband
    // between raise and clear is what prevents it, and this test proves it.
    FusionConfig cfg;
    cfg.raise_threshold      = 0.60F;
    cfg.clear_threshold      = 0.35F;
    cfg.raise_sustain_s      = 0.2;
    cfg.evidence_half_life_s = 30.0;   // essentially no decay over this test
    cfg.cooldown_s           = 60.0;

    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();
    int alerts = 0;

    // Push it over the line and hold it there.
    for (int i = 0; i < 3; ++i) {
        if (engine.update({make_signal(SignalType::Fall, 1.0F, t0)},
                          night_isolated(), plus_ms(t0, i * 150))) {
            ++alerts;
        }
    }
    CHECK_EQ(alerts, 1);

    // Now wobble either side of the RAISE threshold, thirty times. Because the
    // score never falls below CLEAR, the alert must stay active and silent.
    for (int i = 0; i < 30; ++i) {
        const float strength = (i % 2 == 0) ? 0.95F : 0.55F;
        if (engine.update({make_signal(SignalType::Fall, strength, t0)},
                          night_isolated(), plus_ms(t0, 500 + i * 100))) {
            ++alerts;
        }
    }

    // Escalation is permitted, so allow a little headroom — but not thirty.
    CHECK_LT(alerts, 4);
}

TEST("fusion: alert clears only after dropping below the lower threshold") {
    FusionConfig cfg;
    cfg.raise_threshold      = 0.60F;
    cfg.clear_threshold      = 0.30F;
    cfg.raise_sustain_s      = 0.1;
    cfg.evidence_half_life_s = 1.0;

    fusion::FusionEngine engine{cfg, 0};
    const TimePoint t0 = Clock::now();

    (void)engine.update({make_signal(SignalType::Fall, 1.0F, t0),
                         make_signal(SignalType::AudioScream, 1.0F, t0)},
                        night_isolated(), t0);
    (void)engine.update({}, night_isolated(), plus_ms(t0, 200));
    CHECK_EQ(std::string{fusion::to_string(engine.state())}, std::string{"active"});

    // Let everything decay away.
    (void)engine.update({}, night_isolated(), plus_ms(t0, 12000));
    CHECK_EQ(std::string{fusion::to_string(engine.state())},
             std::string{"cooldown"});
}

TEST("fusion: alert explains itself") {
    // An alert with no reason attached is a chore. Every alert must carry the
    // measurements that produced it.
    FusionConfig cfg;
    cfg.raise_sustain_s = 0.0;
    fusion::FusionEngine engine{cfg, 0};

    const TimePoint t0 = Clock::now();

    Signal s = make_signal(SignalType::RapidApproach, 0.95F, t0);
    s.detail = "closing at 3.2 m/s, gap now 1.1 m";

    (void)engine.update({s, make_signal(SignalType::AudioScream, 0.9F, t0)},
                        night_isolated(), t0);
    const auto alert = engine.update({}, night_isolated(), plus_ms(t0, 100));

    CHECK(alert.has_value());
    CHECK(alert->summary.find("m/s") != std::string::npos);
    CHECK_GT(alert->evidence.size(), std::size_t{0});
}

// ---------------------------------------------------------------------------
// Kalman filter
// ---------------------------------------------------------------------------
TEST("kalman: converges on a constant-velocity target") {
    // Feed it a box moving steadily right at 100 px/s and check it learns the
    // velocity rather than merely following the positions.
    track::KalmanBoxFilter kf{BBox{100, 100, 50, 150}, 1.0, 10.0};

    constexpr double dt = 0.1;
    constexpr double vx = 100.0;  // pixels per second

    for (int i = 1; i <= 30; ++i) {
        kf.predict(dt);
        const float x = static_cast<float>(100.0 + vx * dt * i);
        kf.update(BBox{x, 100, 50, 150});
    }

    const auto v = kf.velocity_px_s();
    CHECK_NEAR(v.x, vx, 15.0);
    CHECK_NEAR(v.y, 0.0, 15.0);
}

TEST("kalman: smooths measurement jitter") {
    // A stationary target whose detections wobble. The filtered output should
    // wobble noticeably less — which is exactly why raw box differencing
    // produces fake velocity.
    track::KalmanBoxFilter kf{BBox{100, 100, 50, 150}, 0.1, 30.0};

    const float jitter[] = {2.0F, -3.0F, 1.0F, -2.0F, 3.0F, -1.0F,
                            2.0F, -2.0F, 1.0F, -3.0F};

    double max_deviation = 0.0;
    for (int i = 0; i < 10; ++i) {
        kf.predict(0.1);
        kf.update(BBox{100.0F + jitter[i], 100, 50, 150});

        const BBox out = kf.box();
        max_deviation = std::max(max_deviation,
                                 std::abs(static_cast<double>(out.x) - 100.0));
    }

    // Raw measurements deviate by up to 3 px; the filter should stay tighter.
    CHECK_LT(max_deviation, 3.0);
}

TEST("kalman: predicts through a gap in observations") {
    // Someone walks behind a pillar. The filter must keep them moving so their
    // identity survives the occlusion.
    track::KalmanBoxFilter kf{BBox{0, 100, 50, 150}, 1.0, 10.0};

    for (int i = 1; i <= 20; ++i) {
        kf.predict(0.1);
        kf.update(BBox{static_cast<float>(10.0 * i), 100, 50, 150});
    }

    const float before = kf.box().x;

    // Five frames with no detection at all.
    for (int i = 0; i < 5; ++i) {
        kf.predict(0.1);
    }

    // It should have continued moving in the same direction.
    CHECK_GT(kf.box().x, before);
    // And its uncertainty should have grown, which is how the tracker knows to
    // eventually give up.
    CHECK_GT(kf.position_uncertainty(), 0.0);
}

// ---------------------------------------------------------------------------
// Tracker
// ---------------------------------------------------------------------------
namespace {

geometry::GroundPlane make_uncalibrated_plane() {
    return geometry::GroundPlane{GroundPlaneConfig{}};
}

Detection person_at(float x, float y, float w = 50, float h = 150) {
    Detection d;
    d.box   = BBox{x, y, w, h};
    d.score = 0.9F;
    d.cls   = ObjectClass::Person;
    return d;
}

}  // namespace

TEST("tracker: a stable detection becomes a confirmed track") {
    TrackerConfig cfg;
    cfg.min_hits = 3;
    track::Tracker tracker{cfg};

    const auto plane = make_uncalibrated_plane();
    const RulesConfig rules;
    const TimePoint t0 = Clock::now();

    // Below min_hits: tentative, not reported.
    tracker.update({person_at(100, 100)}, t0, plane, rules);
    CHECK_EQ(tracker.confirmed_count(), std::size_t{0});

    tracker.update({person_at(102, 100)}, plus_ms(t0, 80), plane, rules);
    tracker.update({person_at(104, 100)}, plus_ms(t0, 160), plane, rules);

    CHECK_EQ(tracker.confirmed_count(), std::size_t{1});
}

TEST("tracker: a one-frame false detection never becomes a person") {
    // Directly tests the min_hits guard. Without it, detector noise becomes
    // "people" and the crowd rule fires on an empty corridor.
    TrackerConfig cfg;
    cfg.min_hits = 3;
    track::Tracker tracker{cfg};

    const auto plane = make_uncalibrated_plane();
    const RulesConfig rules;
    const TimePoint t0 = Clock::now();

    tracker.update({person_at(100, 100)}, t0, plane, rules);
    tracker.update({}, plus_ms(t0, 80), plane, rules);
    tracker.update({}, plus_ms(t0, 160), plane, rules);

    CHECK_EQ(tracker.confirmed_count(), std::size_t{0});
}

TEST("tracker: identity survives a brief occlusion") {
    TrackerConfig cfg;
    cfg.min_hits        = 2;
    cfg.max_age_frames  = 15;
    track::Tracker tracker{cfg};

    const auto plane = make_uncalibrated_plane();
    const RulesConfig rules;
    TimePoint t = Clock::now();

    // Walk into view.
    for (int i = 0; i < 6; ++i) {
        tracker.update({person_at(100.0F + 10.0F * static_cast<float>(i), 100)},
                       t, plane, rules);
        t = plus_ms(t, 80);
    }

    const auto before = tracker.confirmed();
    CHECK_EQ(before.size(), std::size_t{1});
    const TrackId id = before[0]->id();

    // Behind a pillar for five frames.
    for (int i = 0; i < 5; ++i) {
        tracker.update({}, t, plane, rules);
        t = plus_ms(t, 80);
    }

    // Out the other side, roughly where the prediction expects.
    tracker.update({person_at(240, 100)}, t, plane, rules);

    const auto after = tracker.confirmed();
    CHECK_EQ(after.size(), std::size_t{1});
    CHECK_EQ(after[0]->id(), id);  // SAME person, not a new one
}

TEST("tracker: two people keep separate identities") {
    TrackerConfig cfg;
    cfg.min_hits = 2;
    track::Tracker tracker{cfg};

    const auto plane = make_uncalibrated_plane();
    const RulesConfig rules;
    TimePoint t = Clock::now();

    for (int i = 0; i < 6; ++i) {
        const float f = static_cast<float>(i);
        tracker.update({person_at(100 + 5 * f, 100), person_at(400 - 5 * f, 100)},
                       t, plane, rules);
        t = plus_ms(t, 80);
    }

    CHECK_EQ(tracker.confirmed_count(), std::size_t{2});

    const auto tracks = tracker.confirmed();
    CHECK(tracks[0]->id() != tracks[1]->id());
}

TEST("tracker: a class never mutates into another class") {
    // A person track must never be handed a car detection just because the
    // boxes overlap.
    TrackerConfig cfg;
    cfg.min_hits = 2;
    track::Tracker tracker{cfg};

    const auto plane = make_uncalibrated_plane();
    const RulesConfig rules;
    TimePoint t = Clock::now();

    for (int i = 0; i < 4; ++i) {
        tracker.update({person_at(100, 100)}, t, plane, rules);
        t = plus_ms(t, 80);
    }

    Detection car = person_at(100, 100);
    car.cls = ObjectClass::Car;
    tracker.update({car}, t, plane, rules);

    // The person track should not have absorbed the car; a separate track is
    // created instead.
    int people = 0;
    int cars   = 0;
    for (const auto* tr : tracker.confirmed()) {
        if (tr->cls() == ObjectClass::Person) ++people;
        if (tr->cls() == ObjectClass::Car)    ++cars;
    }
    CHECK_EQ(people, 1);
}

TEST("tracker: history is trimmed to the configured window") {
    TrackerConfig cfg;
    cfg.min_hits = 1;
    track::Tracker tracker{cfg};

    const auto plane = make_uncalibrated_plane();
    RulesConfig rules;
    rules.history_window_s = 1.0;  // very short, to make the effect visible

    TimePoint t = Clock::now();
    for (int i = 0; i < 100; ++i) {
        tracker.update({person_at(100, 100)}, t, plane, rules);
        t = plus_ms(t, 80);  // 8 seconds total
    }

    const auto tracks = tracker.confirmed();
    CHECK_EQ(tracks.size(), std::size_t{1});

    // 1 second at 12.5 fps is about 13 samples, not 100. Bounded memory even if
    // somebody loiters for an hour.
    CHECK_LT(tracks[0]->history().size(), std::size_t{25});
}
