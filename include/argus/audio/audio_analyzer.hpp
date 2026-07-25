// ---------------------------------------------------------------------------
// argus/audio/audio_analyzer.hpp
//
// Listening for events the camera cannot see.
//
// Plain English: sound travels around corners; light does not. A scream in an
// unlit stairwell, glass breaking behind a door, an impact off-camera — all
// invisible to video, all obvious to a microphone. And audio is close to free:
// analysing a second of sound costs roughly a thousandth of what a second of
// video costs, so this branch runs continuously on every stream while the video
// cascade is busy skipping frames.
//
// It is also an early warning. A scream on camera 3 makes Argus pay closer
// visual attention to camera 3 — audio wakes up video rather than merely
// running alongside it.
//
// HOW IT DECIDES, and why it is deliberately not a neural network:
//
// The same argument as the video rules. Distinct sounds have distinct, well
// understood spectral signatures, and thresholding named measurements is
// explainable, tunable per site, and unit-testable:
//
//   SCREAM       sustained, loud, energy concentrated in the 1-4 kHz vocal
//                band, harmonic rather than noisy, lasting over ~300 ms
//   GLASS BREAK  very sharp onset, energy dominated by frequencies above
//                5 kHz, noise-like rather than tonal, decaying fast
//   IMPACT       broadband burst with a near-instant attack, low spectral
//                centre, decaying within ~200 ms
//
// An optional small neural network can be loaded to refine these decisions; if
// no model file is present, the heuristics run alone and the system works out
// of the box. Same philosophy throughout: a defensible baseline first, a
// learned model only if it beats it.
// ---------------------------------------------------------------------------
#pragma once

#include <array>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "argus/audio/fft.hpp"
#include "argus/audio/mel.hpp"
#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::audio {

/// One classified audio event.
struct AudioDetection {
    AudioEvent  event{AudioEvent::None};
    float       confidence{0.0F};
    TimePoint   at{};
    double      duration_s{0.0};
    std::string detail;   ///< the measurements that produced the decision
};

class AudioAnalyzer {
public:
    AudioAnalyzer(AudioConfig cfg, StreamId stream_id);
    ~AudioAnalyzer();

    AudioAnalyzer(const AudioAnalyzer&)            = delete;
    AudioAnalyzer& operator=(const AudioAnalyzer&) = delete;

    /// Feed a chunk of audio. Returns any events that completed within it.
    ///
    /// Chunks arrive at whatever size the decoder produces, so this buffers
    /// internally and processes fixed-size analysis frames as they fill.
    [[nodiscard]] std::vector<AudioDetection> process(const AudioChunk& chunk);

    /// Convert audio detections into the same Signal type the video rules emit,
    /// so the fusion engine can treat both sources uniformly. Sensor fusion is
    /// far simpler when every sensor speaks the same language.
    [[nodiscard]] static std::vector<Signal> to_signals(
        const std::vector<AudioDetection>& detections);

    /// Most recent loudness, for the debug overlay and metrics.
    [[nodiscard]] float current_level_dbfs() const noexcept { return last_level_dbfs_; }

    void reset();

private:
    /// Analyse one fixed-size frame and update the internal state machine.
    void process_frame(const std::vector<float>& frame, TimePoint at,
                       std::vector<AudioDetection>& out);

    /// The interpretable classifier.
    void classify(const SpectralFeatures& f, TimePoint at,
                  std::vector<AudioDetection>& out);

    [[nodiscard]] bool in_refractory(AudioEvent e, TimePoint now) const;
    void mark_fired(AudioEvent e, TimePoint now);

    AudioConfig cfg_;
    StreamId    stream_id_;

    FFT                fft_;
    MelFilterbank      mel_;
    std::vector<float> window_;

    /// Samples that arrived but did not fill a whole analysis frame yet.
    std::vector<float> pending_;

    std::vector<float> frame_buffer_;
    std::vector<float> magnitudes_;
    std::vector<float> prev_magnitudes_;
    std::vector<float> log_mel_;

    /// Short history of per-frame features, for reasoning about onsets and how
    /// long a sound has been sustained.
    std::deque<SpectralFeatures> feature_history_;
    std::deque<TimePoint>        feature_times_;

    /// Ongoing scream candidate: a scream must be SUSTAINED, so we track how
    /// long the conditions have held rather than firing on a single frame.
    bool      scream_active_{false};
    TimePoint scream_started_{};

    std::array<TimePoint, static_cast<std::size_t>(AudioEvent::Count)> last_fired_{};
    std::array<bool, static_cast<std::size_t>(AudioEvent::Count)>      ever_fired_{};

    float last_level_dbfs_{-90.0F};

    /// Optional learned refinement. Null when no model file was found.
    struct Model;
    std::unique_ptr<Model> model_;
};

}  // namespace argus::audio
