// ---------------------------------------------------------------------------
// argus/fusion/fusion_engine.hpp
//
// Where evidence becomes a decision.
//
// Plain English: no single observation means anything on its own. Someone
// running is late for a bus. Someone in a restricted area took a wrong turn. A
// bang is a door. Fire an alert on any one of these and you have built a
// nuisance, and a nuisance gets switched off within a week — after which it
// protects nobody at all.
//
// So Argus works like a detective. It collects clues, weighs each by how
// telling it is, notices that several arriving together mean far more than any
// one alone, and adjusts for context: the same behaviour at 2 a.m. in an empty
// car park is not the same behaviour at 6 p.m. on a busy walkway.
//
// THREE MECHANISMS:
//
// 1. WEIGHTED EVIDENCE COMBINATION
//    Each signal type has a weight — a fall matters more than loitering. They
//    are combined with a "noisy-OR": the score is one minus the probability
//    that EVERY piece of evidence is a false alarm. Several weak clues stack
//    into a strong conclusion, and the result can never exceed 1 no matter how
//    many arrive.
//
// 2. DECAY
//    Evidence gets stale. A signal from thirty seconds ago should not still be
//    propping up the score, so each decays exponentially with a configurable
//    half-life. The system's memory fades the way a person's suspicion does.
//
// 3. HYSTERESIS  <- the mechanism that makes this usable rather than annoying
//    Two thresholds, not one. The score must climb above `raise` to fire, but
//    then has to fall all the way below the lower `clear` before the alert
//    resets. That gap is a deadband, exactly like a thermostat's: without it, a
//    score hovering at the boundary produces alert-clear-alert-clear twelve
//    times in ten seconds. Twelve alerts is worse than zero, because after the
//    third one the guard mutes notifications for the night.
//
//    There is also a sustain requirement (the score must hold above `raise` for
//    a short period) and a cooldown after firing. Both cost a little latency
//    and buy a great deal of quiet.
// ---------------------------------------------------------------------------
#pragma once

#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::fusion {

/// Everything about the current scene that modulates how alarming a signal is.
struct SceneContext {
    int  people_in_frame{0};
    int  local_hour{12};          ///< 0-23, local time
    bool in_restricted_zone{false};
    float zone_multiplier{1.0F};  ///< from the zone the subject is standing in
};

/// The alert state machine's current position. Exposed for the debug overlay
/// and because "what state is it in?" is a question worth being able to answer.
enum class AlertState {
    Idle,      ///< score below the raise threshold
    Rising,    ///< above raise, waiting out the sustain period
    Active,    ///< alert has fired
    Cooldown,  ///< recently fired; suppressing repeats
};

[[nodiscard]] const char* to_string(AlertState s) noexcept;

class FusionEngine {
public:
    FusionEngine(FusionConfig cfg, StreamId stream_id);

    /// Fold in this frame's signals and advance the state machine.
    /// @return an Alert when one fires this call, otherwise nullopt.
    [[nodiscard]] std::optional<Alert> update(const std::vector<Signal>& signals,
                                              const SceneContext&        context,
                                              TimePoint                  now);

    /// Current fused threat score, 0..1. For the overlay and metrics.
    [[nodiscard]] float score() const noexcept { return current_score_; }

    [[nodiscard]] AlertState state() const noexcept { return state_; }

    /// Everything currently contributing to the score, strongest first.
    /// This is what makes an alert explainable.
    [[nodiscard]] std::vector<Signal> active_evidence(TimePoint now) const;

    /// One-line explanation of the current score, e.g.
    /// "rapid_approach (0.55) + audio_scream (0.80) x night(1.4)".
    [[nodiscard]] std::string explain(TimePoint now) const;

    void reset();

    /// The default weight table. Public so the tests and the docs can assert
    /// against the same numbers the engine actually uses.
    [[nodiscard]] static std::vector<float> default_weights();

private:
    struct Evidence {
        Signal    signal;
        TimePoint received_at;
    };

    [[nodiscard]] float compute_score(const SceneContext& ctx, TimePoint now) const;
    [[nodiscard]] float weight_for(SignalType t) const;
    [[nodiscard]] Severity severity_for(float score) const;
    [[nodiscard]] std::string summarise(const SceneContext& ctx) const;
    [[nodiscard]] bool is_night(int hour) const;

    void prune(TimePoint now);

    FusionConfig cfg_;
    StreamId     stream_id_;

    std::deque<Evidence> evidence_;

    AlertState state_{AlertState::Idle};
    TimePoint  rising_since_{};
    TimePoint  last_alert_{};
    bool       ever_alerted_{false};

    float    current_score_{0.0F};
    Severity last_severity_{Severity::Info};
};

}  // namespace argus::fusion
