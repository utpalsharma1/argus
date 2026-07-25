#include "argus/audio/audio_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

namespace argus::audio {
namespace {

constexpr const char* kMod = "audio";

std::string fmt0(double v) {
    std::ostringstream oss;
    oss.setf(std::ios::fixed);
    oss.precision(0);
    oss << v;
    return oss.str();
}

std::string fmt2(double v) {
    std::ostringstream oss;
    oss.setf(std::ios::fixed);
    oss.precision(2);
    oss << v;
    return oss.str();
}

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

/// Map a measurement onto 0..1 given where it starts to matter and where it
/// saturates. Used to turn each raw feature into a confidence contribution.
double score_above(double value, double start, double full) {
    if (full <= start) {
        return value >= start ? 1.0 : 0.0;
    }
    return clamp01((value - start) / (full - start));
}

double score_within(double value, double lo, double hi) {
    if (value < lo || value > hi) {
        return 0.0;
    }
    // Peak in the middle of the band, tapering to the edges.
    const double mid  = (lo + hi) * 0.5;
    const double half = (hi - lo) * 0.5;
    return clamp01(1.0 - std::abs(value - mid) / half);
}

}  // namespace

// ---------------------------------------------------------------------------
// Optional learned model
//
// A tiny fully-connected network: features -> hidden -> event scores. Stored as
// plain JSON so it can be inspected, diffed and version-controlled like any
// other config. If the file is missing, the heuristics run alone.
// ---------------------------------------------------------------------------
struct AudioAnalyzer::Model {
    std::vector<std::vector<float>> w1;  ///< hidden x input
    std::vector<float>              b1;
    std::vector<std::vector<float>> w2;  ///< output x hidden
    std::vector<float>              b2;
    std::size_t input_dim{0};
    bool        loaded{false};

    /// Run the network. Returns one score per AudioEvent.
    [[nodiscard]] std::vector<float> infer(const std::vector<float>& x) const {
        std::vector<float> h(b1.size(), 0.0F);
        for (std::size_t i = 0; i < b1.size(); ++i) {
            float sum = b1[i];
            for (std::size_t j = 0; j < x.size() && j < w1[i].size(); ++j) {
                sum += w1[i][j] * x[j];
            }
            h[i] = std::max(0.0F, sum);  // ReLU
        }

        std::vector<float> out(b2.size(), 0.0F);
        for (std::size_t i = 0; i < b2.size(); ++i) {
            float sum = b2[i];
            for (std::size_t j = 0; j < h.size() && j < w2[i].size(); ++j) {
                sum += w2[i][j] * h[j];
            }
            out[i] = 1.0F / (1.0F + std::exp(-sum));  // sigmoid
        }
        return out;
    }
};

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------
AudioAnalyzer::AudioAnalyzer(AudioConfig cfg, StreamId stream_id)
    : cfg_{std::move(cfg)},
      stream_id_{stream_id},
      fft_{static_cast<std::size_t>(cfg_.frame_size)},
      mel_{static_cast<std::size_t>(cfg_.n_mels),
           static_cast<std::size_t>(cfg_.frame_size) / 2 + 1,
           static_cast<double>(cfg_.sample_rate)},
      window_{hann_window(static_cast<std::size_t>(cfg_.frame_size))} {
    pending_.reserve(static_cast<std::size_t>(cfg_.frame_size) * 4);

    // Try the optional learned model. Absence is normal, not an error.
    std::ifstream in{cfg_.model_path};
    if (in) {
        try {
            nlohmann::json j;
            in >> j;

            auto m = std::make_unique<Model>();
            m->w1        = j.at("w1").get<std::vector<std::vector<float>>>();
            m->b1        = j.at("b1").get<std::vector<float>>();
            m->w2        = j.at("w2").get<std::vector<std::vector<float>>>();
            m->b2        = j.at("b2").get<std::vector<float>>();
            m->input_dim = m->w1.empty() ? 0 : m->w1[0].size();
            m->loaded    = true;

            model_ = std::move(m);
            LOG_INFO(kMod, "loaded audio model " << cfg_.model_path << " ("
                                                 << model_->input_dim
                                                 << " inputs, " << model_->b1.size()
                                                 << " hidden)");
        } catch (const std::exception& e) {
            LOG_WARN(kMod, "audio model " << cfg_.model_path
                                          << " failed to load (" << e.what()
                                          << ") — using heuristics only");
            model_.reset();
        }
    } else {
        LOG_INFO(kMod, "no audio model at " << cfg_.model_path
                                            << " — using interpretable "
                                               "heuristics (this is fine)");
    }
}

AudioAnalyzer::~AudioAnalyzer() = default;

void AudioAnalyzer::reset() {
    pending_.clear();
    prev_magnitudes_.clear();
    feature_history_.clear();
    feature_times_.clear();
    scream_active_ = false;
}

// ---------------------------------------------------------------------------
// Framing
// ---------------------------------------------------------------------------
std::vector<AudioDetection> AudioAnalyzer::process(const AudioChunk& chunk) {
    std::vector<AudioDetection> out;

    if (!cfg_.enabled || chunk.samples.empty()) {
        return out;
    }

    metrics::ScopedTimer timer{metrics::histogram("audio.process")};

    pending_.insert(pending_.end(), chunk.samples.begin(), chunk.samples.end());

    const auto frame_size = static_cast<std::size_t>(cfg_.frame_size);
    const auto hop        = static_cast<std::size_t>(cfg_.hop_size);

    // Slide a window along the buffer, advancing by `hop` each time. Overlapping
    // windows (hop < frame_size) matter because a short event landing on a
    // window boundary would otherwise be split across two frames and look weak
    // in both.
    std::size_t offset = 0;
    while (offset + frame_size <= pending_.size()) {
        frame_buffer_.assign(pending_.begin() + static_cast<std::ptrdiff_t>(offset),
                             pending_.begin() +
                                 static_cast<std::ptrdiff_t>(offset + frame_size));

        process_frame(frame_buffer_, chunk.captured_at, out);
        offset += hop;
    }

    // Keep the tail that did not fill a frame; it will be the start of the next.
    if (offset > 0) {
        pending_.erase(pending_.begin(),
                       pending_.begin() + static_cast<std::ptrdiff_t>(offset));
    }

    // Bound memory if the consumer somehow stops keeping up.
    if (pending_.size() > frame_size * 64) {
        pending_.erase(pending_.begin(),
                       pending_.end() - static_cast<std::ptrdiff_t>(frame_size * 8));
    }

    return out;
}

void AudioAnalyzer::process_frame(const std::vector<float>& frame, TimePoint at,
                                  std::vector<AudioDetection>& out) {
    // Taper the edges before transforming — see hann_window() for why.
    std::vector<float> windowed = frame;
    apply_window(windowed, window_);

    fft_.magnitude(windowed, magnitudes_);

    const SpectralFeatures f =
        compute_features(magnitudes_, prev_magnitudes_, frame,
                         static_cast<double>(cfg_.sample_rate));

    prev_magnitudes_ = magnitudes_;
    last_level_dbfs_ = f.rms_dbfs;

    metrics::gauge("audio.level_dbfs").set(static_cast<double>(f.rms_dbfs));

    feature_history_.push_back(f);
    feature_times_.push_back(at);
    while (feature_history_.size() > static_cast<std::size_t>(cfg_.context_frames)) {
        feature_history_.pop_front();
        feature_times_.pop_front();
    }

    // Below the noise floor there is nothing to classify, and running the
    // classifier on near-silence is how you get a system that hallucinates
    // screams in an empty room at 3 a.m.
    if (f.rms_dbfs < cfg_.noise_floor_dbfs) {
        scream_active_ = false;
        return;
    }

    classify(f, at, out);
}

// ---------------------------------------------------------------------------
// The classifier
// ---------------------------------------------------------------------------
void AudioAnalyzer::classify(const SpectralFeatures& f, TimePoint at,
                             std::vector<AudioDetection>& out) {
    // ---- SCREAM ------------------------------------------------------------
    //
    // Loud, energy concentrated in the vocal band, harmonic rather than noisy,
    // and — critically — SUSTAINED. A single loud frame is a bang; a scream
    // lasts. Requiring duration is what stops this firing on door slams.
    {
        const double loudness = score_above(f.rms_dbfs, -35.0, -10.0);
        const double vocal    = score_above(f.vocal_band_ratio, 0.35, 0.65);
        const double pitch    = score_within(f.centroid_hz, 700.0, 3500.0);
        // Low flatness means tonal/harmonic — a voice, not hiss.
        const double tonal    = 1.0 - clamp01(static_cast<double>(f.flatness) / 0.5);

        const double frame_score =
            0.30 * loudness + 0.30 * vocal + 0.25 * pitch + 0.15 * tonal;

        if (frame_score > 0.55) {
            if (!scream_active_) {
                scream_active_  = true;
                scream_started_ = at;
            }

            const double held_s = ms_between(scream_started_, at) / 1000.0;

            if (held_s >= 0.30 && !in_refractory(AudioEvent::Scream, at)) {
                double confidence = frame_score;
                if (model_ && model_->loaded) {
                    // Blend heuristic and learned score when a model exists.
                    const std::vector<float> x{
                        f.rms_dbfs / 90.0F, f.centroid_hz / 8000.0F,
                        f.rolloff_hz / 8000.0F, f.flux,
                        f.zero_crossing_rate, f.vocal_band_ratio,
                        f.high_band_ratio, f.bandwidth_hz / 8000.0F, f.flatness};
                    const std::vector<float> scores = model_->infer(x);
                    const auto idx = static_cast<std::size_t>(AudioEvent::Scream);
                    if (idx < scores.size()) {
                        confidence = 0.5 * confidence +
                                     0.5 * static_cast<double>(scores[idx]);
                    }
                }

                if (confidence >= cfg_.scream_threshold) {
                    AudioDetection d;
                    d.event      = AudioEvent::Scream;
                    d.confidence = static_cast<float>(confidence);
                    d.at         = at;
                    d.duration_s = held_s;
                    d.detail = "sustained " + fmt2(held_s) + " s, " +
                               fmt0(f.rms_dbfs) + " dBFS, " +
                               fmt0(f.vocal_band_ratio * 100.0) +
                               "% energy in 1-4 kHz, centroid " +
                               fmt0(f.centroid_hz) + " Hz";
                    out.push_back(std::move(d));
                    mark_fired(AudioEvent::Scream, at);
                    LOG_INFO(kMod, "[stream " << stream_id_ << "] SCREAM: "
                                              << out.back().detail);
                }
            }
        } else {
            scream_active_ = false;
        }
    }

    // ---- GLASS BREAK -------------------------------------------------------
    //
    // A sudden burst dominated by very high frequencies and noise-like rather
    // than tonal. Short: glass is over in a few hundred milliseconds.
    if (!in_refractory(AudioEvent::GlassBreak, at)) {
        const double onset  = score_above(f.flux, 0.25, 0.60);
        const double high   = score_above(f.high_band_ratio, 0.30, 0.60);
        const double noisy  = score_above(f.flatness, 0.25, 0.55);
        const double bright = score_above(f.centroid_hz, 3000.0, 6000.0);
        const double loud   = score_above(f.rms_dbfs, -40.0, -15.0);

        const double confidence =
            0.25 * onset + 0.30 * high + 0.20 * noisy + 0.15 * bright + 0.10 * loud;

        if (confidence >= cfg_.glass_threshold) {
            AudioDetection d;
            d.event      = AudioEvent::GlassBreak;
            d.confidence = static_cast<float>(confidence);
            d.at         = at;
            d.detail = fmt0(f.high_band_ratio * 100.0) + "% energy above 5 kHz, " +
                       "flux " + fmt2(f.flux) + ", flatness " + fmt2(f.flatness);
            out.push_back(std::move(d));
            mark_fired(AudioEvent::GlassBreak, at);
            LOG_INFO(kMod, "[stream " << stream_id_ << "] GLASS: "
                                      << out.back().detail);
        }
    }

    // ---- IMPACT ------------------------------------------------------------
    //
    // A broadband thump with a near-instant attack and low spectral centre.
    // Deliberately given a high threshold, because doors close all day and an
    // alert for every one of them is exactly how a system gets switched off.
    if (!in_refractory(AudioEvent::Impact, at)) {
        const double onset = score_above(f.flux, 0.40, 0.80);
        const double low   = 1.0 - clamp01(static_cast<double>(f.centroid_hz) / 2500.0);
        const double wide  = score_above(f.bandwidth_hz, 1200.0, 3000.0);
        const double loud  = score_above(f.rms_dbfs, -30.0, -8.0);

        const double confidence =
            0.40 * onset + 0.20 * low + 0.15 * wide + 0.25 * loud;

        if (confidence >= cfg_.impact_threshold) {
            AudioDetection d;
            d.event      = AudioEvent::Impact;
            d.confidence = static_cast<float>(confidence);
            d.at         = at;
            d.detail = "sharp onset (flux " + fmt2(f.flux) + "), centroid " +
                       fmt0(f.centroid_hz) + " Hz, " + fmt0(f.rms_dbfs) + " dBFS";
            out.push_back(std::move(d));
            mark_fired(AudioEvent::Impact, at);
        }
    }
}

// ---------------------------------------------------------------------------
// Refractory
// ---------------------------------------------------------------------------
bool AudioAnalyzer::in_refractory(AudioEvent e, TimePoint now) const {
    const auto idx = static_cast<std::size_t>(e);
    if (idx >= ever_fired_.size() || !ever_fired_[idx]) {
        return false;
    }
    return ms_between(last_fired_[idx], now) / 1000.0 < cfg_.refractory_s;
}

void AudioAnalyzer::mark_fired(AudioEvent e, TimePoint now) {
    const auto idx = static_cast<std::size_t>(e);
    if (idx < last_fired_.size()) {
        last_fired_[idx]  = now;
        ever_fired_[idx]  = true;
    }
    metrics::counter("audio.events").inc();
}

// ---------------------------------------------------------------------------
// Bridge to the fusion engine
// ---------------------------------------------------------------------------
std::vector<Signal> AudioAnalyzer::to_signals(
    const std::vector<AudioDetection>& detections) {
    std::vector<Signal> signals;
    signals.reserve(detections.size());

    for (const auto& d : detections) {
        Signal s;
        switch (d.event) {
            case AudioEvent::Scream:      s.type = SignalType::AudioScream;     break;
            case AudioEvent::GlassBreak:  s.type = SignalType::AudioGlassBreak; break;
            case AudioEvent::Impact:      s.type = SignalType::AudioImpact;     break;
            default:                      continue;
        }
        s.strength = d.confidence;
        s.at       = d.at;
        s.detail   = d.detail;
        signals.push_back(std::move(s));
    }

    return signals;
}

}  // namespace argus::audio
