#include "argus/fusion/fusion_engine.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

namespace argus::fusion {
namespace {
constexpr const char* kMod = "fusion";
}

const char* to_string(AlertState s) noexcept {
    switch (s) {
        case AlertState::Idle:     return "idle";
        case AlertState::Rising:   return "rising";
        case AlertState::Active:   return "active";
        case AlertState::Cooldown: return "cooldown";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// Default weights
//
// How much each kind of evidence contributes on its own. These are judgements,
// not measurements, and they are the right thing to tune first when a site
// reports too many or too few alerts.
//
// The ordering is the defensible part: a fall or a scream is close to
// self-evidently worth a look; running or loitering alone is barely worth
// mentioning and exists mainly to push a score over the line when combined
// with something else.
// ---------------------------------------------------------------------------
std::vector<float> FusionEngine::default_weights() {
    std::vector<float> w(static_cast<std::size_t>(SignalType::Count), 0.3F);

    w[static_cast<std::size_t>(SignalType::Running)]         = 0.25F;
    w[static_cast<std::size_t>(SignalType::RapidApproach)]   = 0.55F;
    w[static_cast<std::size_t>(SignalType::Fall)]            = 0.85F;
    w[static_cast<std::size_t>(SignalType::Loitering)]       = 0.20F;
    w[static_cast<std::size_t>(SignalType::Crowding)]        = 0.35F;
    w[static_cast<std::size_t>(SignalType::ErraticMotion)]   = 0.70F;
    w[static_cast<std::size_t>(SignalType::ZoneIntrusion)]   = 0.40F;
    w[static_cast<std::size_t>(SignalType::Tailgating)]      = 0.30F;
    w[static_cast<std::size_t>(SignalType::AudioScream)]     = 0.80F;
    w[static_cast<std::size_t>(SignalType::AudioGlassBreak)] = 0.60F;
    w[static_cast<std::size_t>(SignalType::AudioImpact)]     = 0.35F;

    return w;
}

FusionEngine::FusionEngine(FusionConfig cfg, StreamId stream_id)
    : cfg_{std::move(cfg)}, stream_id_{stream_id} {
    if (cfg_.signal_weights.size() != static_cast<std::size_t>(SignalType::Count)) {
        cfg_.signal_weights = default_weights();
    }
}

void FusionEngine::reset() {
    evidence_.clear();
    state_         = AlertState::Idle;
    current_score_ = 0.0F;
    ever_alerted_  = false;
}

float FusionEngine::weight_for(SignalType t) const {
    const auto idx = static_cast<std::size_t>(t);
    if (idx >= cfg_.signal_weights.size()) {
        return 0.3F;
    }
    return cfg_.signal_weights[idx];
}

bool FusionEngine::is_night(int hour) const {
    const int from = cfg_.night_from_hour;
    const int to   = cfg_.night_to_hour;
    if (from == to) {
        return false;
    }
    if (from < to) {
        return hour >= from && hour < to;
    }
    return hour >= from || hour < to;  // wraps midnight
}

void FusionEngine::prune(TimePoint now) {
    while (!evidence_.empty() &&
           ms_between(evidence_.front().received_at, now) / 1000.0 >
               cfg_.evidence_window_s) {
        evidence_.pop_front();
    }
}

// ---------------------------------------------------------------------------
// Scoring
// ---------------------------------------------------------------------------
float FusionEngine::compute_score(const SceneContext& ctx, TimePoint now) const {
    if (evidence_.empty()) {
        return 0.0F;
    }

    // ---- Noisy-OR combination ---------------------------------------------
    //
    // Treat each piece of evidence as an independent chance that something is
    // genuinely wrong. The probability that NOTHING is wrong is the product of
    // all the individual "this one is a false alarm" probabilities, so:
    //
    //     score = 1 - Π (1 - weight_i * strength_i * decay_i)
    //
    // Three weak clues at 0.3 combine to 0.66 — meaningfully more than any one,
    // but not the 0.9 that naive addition would give. And no matter how many
    // signals pile up, the result stays below 1. That boundedness is what stops
    // a busy scene from saturating the score purely by volume.
    double p_nothing = 1.0;

    for (const auto& e : evidence_) {
        const double age_s = ms_between(e.received_at, now) / 1000.0;

        // Exponential decay with the configured half-life: after one half-life
        // a signal counts half as much, after two a quarter, and so on.
        const double decay =
            std::pow(0.5, age_s / std::max(0.1, cfg_.evidence_half_life_s));

        const double contribution =
            static_cast<double>(weight_for(e.signal.type)) *
            static_cast<double>(std::clamp(e.signal.strength, 0.0F, 1.0F)) *
            decay;

        p_nothing *= (1.0 - std::clamp(contribution, 0.0, 0.999));
    }

    double score = 1.0 - p_nothing;

    // ---- Context multipliers ----------------------------------------------
    //
    // The same behaviour is not equally alarming everywhere or at every hour.
    // These are the "detective's instincts" layer.

    if (is_night(ctx.local_hour)) {
        score *= static_cast<double>(cfg_.night_multiplier);
    }

    // Isolation. Two people alone in a dark car park is a different situation
    // from the same two people in a crowd of thirty — help is at hand in one
    // and not the other.
    if (ctx.people_in_frame > 0 &&
        ctx.people_in_frame <= cfg_.isolation_max_people) {
        score *= static_cast<double>(cfg_.isolation_multiplier);
    }

    // Conversely, a busy scene damps the score — and it damps PROGRESSIVELY.
    //
    // A single flat step was not enough. On test footage of two friends hugging
    // on a walkway with eighteen other people present, the rapid-approach
    // signal was entirely genuine — they really did run at each other — and one
    // multiplication by 0.75 still left the score above the alert threshold.
    //
    // The intuition the flat version missed: a crowd is not merely context, it
    // is *help*. Eighteen witnesses on a bright walkway is a fundamentally
    // different situation from the same two people alone in a car park, and it
    // should become progressively less alarming as the crowd grows rather than
    // falling off a single cliff at six people.
    //
    // Raising the damping factor to a power that grows with crowd size does
    // that smoothly, and the cap stops a very large crowd suppressing
    // everything entirely — a stabbing in a packed concourse is still a
    // stabbing.
    if (ctx.people_in_frame >= cfg_.crowd_damping_min_people) {
        const int excess = ctx.people_in_frame - cfg_.crowd_damping_min_people;
        const double exponent =
            std::min(1.0 + static_cast<double>(excess) * 0.15, 3.0);
        score *= std::pow(static_cast<double>(cfg_.crowd_damping), exponent);
    }

    if (ctx.in_restricted_zone) {
        score *= static_cast<double>(ctx.zone_multiplier);
    }

    return static_cast<float>(std::clamp(score, 0.0, 1.0));
}

Severity FusionEngine::severity_for(float score) const {
    if (score >= cfg_.severity_critical_at) return Severity::Critical;
    if (score >= cfg_.severity_high_at)     return Severity::High;
    if (score >= cfg_.severity_medium_at)   return Severity::Medium;
    return Severity::Low;
}

// ---------------------------------------------------------------------------
// The state machine
// ---------------------------------------------------------------------------
std::optional<Alert> FusionEngine::update(const std::vector<Signal>& signals,
                                          const SceneContext&        context,
                                          TimePoint                  now) {
    metrics::ScopedTimer timer{metrics::histogram("fusion.update")};

    for (const auto& s : signals) {
        evidence_.push_back(Evidence{s, now});
    }

    prune(now);

    current_score_ = compute_score(context, now);
    metrics::gauge("fusion.score").set(static_cast<double>(current_score_));

    std::optional<Alert> alert;

    switch (state_) {
        // -------------------------------------------------------------------
        case AlertState::Idle: {
            if (current_score_ >= cfg_.raise_threshold) {
                state_        = AlertState::Rising;
                rising_since_ = now;
                LOG_DEBUG(kMod, "[stream " << stream_id_ << "] rising, score "
                                           << current_score_);
            }
            break;
        }

        // -------------------------------------------------------------------
        case AlertState::Rising: {
            // The score must HOLD above the threshold, not merely touch it. A
            // single frame's spike — one bad detection, one glitchy speed
            // estimate — dies here instead of becoming an alert.
            if (current_score_ < cfg_.raise_threshold) {
                state_ = AlertState::Idle;
                break;
            }

            const double held_s = ms_between(rising_since_, now) / 1000.0;
            if (held_s < cfg_.raise_sustain_s) {
                break;  // keep waiting
            }

            // ---- FIRE ------------------------------------------------------
            Alert a;
            a.stream_id = stream_id_;
            a.score     = current_score_;
            a.severity  = severity_for(current_score_);
            a.raised_at = now;
            a.wall_time = WallClock::now();
            a.evidence  = active_evidence(now);
            a.summary   = summarise(context);

            state_        = AlertState::Active;
            last_alert_   = now;
            ever_alerted_ = true;
            last_severity_ = a.severity;

            metrics::counter("fusion.alerts").inc();
            LOG_WARN(kMod, "[stream " << stream_id_ << "] ALERT "
                                      << to_string(a.severity) << " score "
                                      << current_score_ << " :: " << a.summary);

            alert = std::move(a);
            break;
        }

        // -------------------------------------------------------------------
        case AlertState::Active: {
            // THE DEADBAND. Note this compares against clear_threshold, which
            // is strictly lower than raise_threshold. A score oscillating
            // around the raise threshold does not toggle the alert, because
            // clearing requires falling all the way to the lower line.
            if (current_score_ < cfg_.clear_threshold) {
                state_ = AlertState::Cooldown;
                LOG_DEBUG(kMod, "[stream " << stream_id_
                                           << "] cleared, entering cooldown");
                break;
            }

            // Escalation is allowed to bypass the cooldown: if a situation gets
            // materially worse while an alert is already active, that is worth
            // a second notification. Suppressing it would be the wrong kind of
            // quiet.
            const Severity now_sev = severity_for(current_score_);
            if (static_cast<int>(now_sev) > static_cast<int>(last_severity_)) {
                Alert a;
                a.stream_id = stream_id_;
                a.score     = current_score_;
                a.severity  = now_sev;
                a.raised_at = now;
                a.wall_time = WallClock::now();
                a.evidence  = active_evidence(now);
                a.summary   = "ESCALATED: " + summarise(context);

                last_severity_ = now_sev;
                last_alert_    = now;

                metrics::counter("fusion.escalations").inc();
                LOG_WARN(kMod, "[stream " << stream_id_ << "] ESCALATION to "
                                          << to_string(now_sev));
                alert = std::move(a);
            }
            break;
        }

        // -------------------------------------------------------------------
        case AlertState::Cooldown: {
            const double since_s = ms_between(last_alert_, now) / 1000.0;
            if (since_s >= cfg_.cooldown_s) {
                state_         = AlertState::Idle;
                last_severity_ = Severity::Info;
            } else if (current_score_ >= cfg_.raise_threshold) {
                // Still noisy during cooldown: go back to Active without
                // re-alerting, so we do not spam but also do not pretend the
                // situation ended.
                state_ = AlertState::Active;
            }
            break;
        }
    }

    return alert;
}

// ---------------------------------------------------------------------------
// Explanation
// ---------------------------------------------------------------------------
std::vector<Signal> FusionEngine::active_evidence(TimePoint now) const {
    std::vector<Signal> out;
    out.reserve(evidence_.size());

    for (const auto& e : evidence_) {
        const double age_s = ms_between(e.received_at, now) / 1000.0;
        if (age_s > cfg_.evidence_window_s) {
            continue;
        }

        Signal s = e.signal;
        // Report the DECAYED strength, so the evidence list shows what each
        // clue is contributing right now rather than what it was worth when it
        // arrived.
        const double decay =
            std::pow(0.5, age_s / std::max(0.1, cfg_.evidence_half_life_s));
        s.strength = static_cast<float>(static_cast<double>(s.strength) * decay);

        out.push_back(std::move(s));
    }

    std::sort(out.begin(), out.end(), [this](const Signal& a, const Signal& b) {
        return weight_for(a.type) * a.strength > weight_for(b.type) * b.strength;
    });

    return out;
}

std::string FusionEngine::explain(TimePoint now) const {
    const std::vector<Signal> ev = active_evidence(now);
    if (ev.empty()) {
        return "no active evidence";
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);

    for (std::size_t i = 0; i < ev.size() && i < 4; ++i) {
        if (i > 0) {
            oss << " + ";
        }
        oss << to_string(ev[i].type) << "(" << ev[i].strength << ")";
    }
    if (ev.size() > 4) {
        oss << " + " << (ev.size() - 4) << " more";
    }
    oss << " = " << current_score_;

    return oss.str();
}

std::string FusionEngine::summarise(const SceneContext& ctx) const {
    const std::vector<Signal> ev = active_evidence(Clock::now());

    std::ostringstream oss;

    if (!ev.empty()) {
        // Lead with the strongest piece of evidence and its actual measurement.
        // "closing at 3.2 m/s, gap now 1.1 m" is a sentence a guard can act on;
        // "threat 0.84" is not.
        oss << to_string(ev[0].type);
        if (!ev[0].detail.empty()) {
            oss << " (" << ev[0].detail << ")";
        }
        if (ev.size() > 1) {
            oss << ", with " << to_string(ev[1].type);
            if (!ev[1].detail.empty()) {
                oss << " (" << ev[1].detail << ")";
            }
        }
        if (ev.size() > 2) {
            oss << " and " << (ev.size() - 2) << " further signal(s)";
        }
    } else {
        oss << "threat threshold exceeded";
    }

    // The context is part of the reason, so it belongs in the sentence.
    oss << " [" << ctx.people_in_frame << " people";
    if (is_night(ctx.local_hour)) {
        oss << ", night";
    }
    if (ctx.in_restricted_zone) {
        oss << ", restricted zone";
    }
    oss << "]";

    return oss.str();
}

}  // namespace argus::fusion
