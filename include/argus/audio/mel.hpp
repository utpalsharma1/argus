// ---------------------------------------------------------------------------
// argus/audio/mel.hpp
//
// Mel filterbank and spectral features.
//
// Plain English: the FFT gives energy at every frequency, evenly spaced — 0 Hz,
// 31 Hz, 62 Hz, and so on up to 8000 Hz. That is not how hearing works. Humans
// discriminate low frequencies very finely and high frequencies coarsely: the
// gap between 100 Hz and 200 Hz sounds enormous, while 5000 Hz and 5100 Hz
// sound identical.
//
// The mel scale rescales frequency to match that perception. Grouping the FFT
// bins into mel-spaced bands does two things: it compresses 257 numbers into
// 40, and the 40 that remain carry the information a listener would actually
// use.
//
// This file also computes a handful of classic descriptors — brightness,
// noisiness, sharpness of attack — which are what the event classifier actually
// thresholds on.
// ---------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <vector>

namespace argus::audio {

/// Convert Hz to mels. The formula is empirical, fitted to listening
/// experiments in the 1930s, and still the standard.
[[nodiscard]] double hz_to_mel(double hz);
[[nodiscard]] double mel_to_hz(double mel);

/// A bank of overlapping triangular filters spaced evenly on the mel scale.
///
/// Each filter sums the FFT bins in its band, weighted so that the response
/// peaks at the band centre and falls linearly to zero at its neighbours'
/// centres. Overlapping triangles rather than hard boundaries means a tone
/// sitting between two bands contributes smoothly to both, instead of jumping
/// discontinuously from one to the other.
class MelFilterbank {
public:
    /// @param n_mels      number of output bands (40 is standard for speech)
    /// @param n_fft_bins  FFT bins per frame, i.e. fft_size/2 + 1
    /// @param sample_rate audio sample rate in Hz
    /// @param f_min       lowest frequency of interest
    /// @param f_max       highest; defaults to Nyquist
    MelFilterbank(std::size_t n_mels, std::size_t n_fft_bins, double sample_rate,
                  double f_min = 40.0, double f_max = 0.0);

    /// Apply the bank to a magnitude spectrum, producing `n_mels` energies.
    void apply(const std::vector<float>& magnitudes,
               std::vector<float>&       mel_energies) const;

    /// Apply, then take the logarithm. Log compression matters because loudness
    /// is perceived logarithmically — and because it stops one loud event
    /// dominating every feature that follows.
    void apply_log(const std::vector<float>& magnitudes,
                   std::vector<float>&       log_mel) const;

    [[nodiscard]] std::size_t n_mels() const noexcept { return n_mels_; }

private:
    std::size_t n_mels_;
    std::size_t n_fft_bins_;

    /// Row-major weight matrix, n_mels x n_fft_bins. Mostly zeros — each filter
    /// touches only a narrow band — but at 40x257 the dense form is 41 kB and
    /// far simpler than a sparse structure.
    std::vector<float> weights_;
};

// ---------------------------------------------------------------------------
// Spectral descriptors
//
// These are the interpretable audio features — the audio equivalent of "4 m/s"
// rather than "0.84". Each one has a plain-English meaning, stated below.
// ---------------------------------------------------------------------------
struct SpectralFeatures {
    /// Loudness, in dB relative to full scale. Silence is around -90; a shout
    /// close to the microphone approaches 0.
    float rms_dbfs{-90.0F};

    /// "Brightness" — the centre of mass of the spectrum, in Hz. A scream sits
    /// high; a door slam sits low.
    float centroid_hz{0.0F};

    /// Frequency below which 85% of the energy lies, in Hz. Breaking glass
    /// pushes this very high because of the shard resonances.
    float rolloff_hz{0.0F};

    /// How much the spectrum changed since the previous frame. A large value
    /// means a sudden onset — a bang, a smash — rather than continuous sound.
    float flux{0.0F};

    /// How often the waveform crosses zero. High for noisy, hissy, unvoiced
    /// sounds; low for pitched, tonal ones. Cheap and surprisingly informative.
    float zero_crossing_rate{0.0F};

    /// Fraction of energy in the 1-4 kHz band, where human vocal effort peaks.
    /// A scream concentrates here; traffic rumble does not.
    float vocal_band_ratio{0.0F};

    /// Fraction of energy above 5 kHz. Breaking glass is dominated by this.
    float high_band_ratio{0.0F};

    /// Spread of the spectrum around the centroid, in Hz. Distinguishes a pure
    /// tone (narrow) from broadband noise (wide).
    float bandwidth_hz{0.0F};

    /// Ratio of geometric to arithmetic mean of the spectrum, 0..1. Near 1
    /// means noise-like; near 0 means tonal. Formally: spectral flatness.
    float flatness{0.0F};
};

/// Compute every descriptor from one frame's magnitude spectrum.
///
/// @param magnitudes    FFT magnitudes for this frame
/// @param prev_magnitudes previous frame's, for flux. Pass an empty vector for
///                        the first frame.
/// @param samples       the time-domain samples, needed for zero-crossing rate
/// @param sample_rate
[[nodiscard]] SpectralFeatures compute_features(
    const std::vector<float>& magnitudes,
    const std::vector<float>& prev_magnitudes,
    const std::vector<float>& samples,
    double                    sample_rate);

}  // namespace argus::audio
