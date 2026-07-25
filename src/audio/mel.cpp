#include "argus/audio/mel.hpp"

#include <algorithm>
#include <cmath>

namespace argus::audio {
namespace {

/// Small constant added before taking logarithms, so silence produces a large
/// negative number instead of -infinity (which then poisons every downstream
/// arithmetic operation with NaN).
constexpr float kLogFloor = 1e-10F;

}  // namespace

double hz_to_mel(double hz) {
    return 2595.0 * std::log10(1.0 + hz / 700.0);
}

double mel_to_hz(double mel) {
    return 700.0 * (std::pow(10.0, mel / 2595.0) - 1.0);
}

MelFilterbank::MelFilterbank(std::size_t n_mels, std::size_t n_fft_bins,
                             double sample_rate, double f_min, double f_max)
    : n_mels_{n_mels}, n_fft_bins_{n_fft_bins} {
    if (f_max <= 0.0) {
        f_max = sample_rate / 2.0;  // Nyquist: the highest representable frequency
    }

    weights_.assign(n_mels_ * n_fft_bins_, 0.0F);

    // Place n_mels + 2 points evenly on the MEL scale, then convert back to Hz.
    // Even spacing in mels becomes progressively wider spacing in Hz, which is
    // exactly the perceptual behaviour we want. The two extra points are the
    // outer edges of the first and last triangles.
    const double mel_min = hz_to_mel(f_min);
    const double mel_max = hz_to_mel(f_max);

    std::vector<double> centres_hz(n_mels_ + 2);
    for (std::size_t i = 0; i < centres_hz.size(); ++i) {
        const double mel = mel_min + (mel_max - mel_min) *
                                         static_cast<double>(i) /
                                         static_cast<double>(n_mels_ + 1);
        centres_hz[i] = mel_to_hz(mel);
    }

    // Convert those Hz positions into FFT bin indices.
    const double bin_width = sample_rate / (2.0 * static_cast<double>(n_fft_bins_ - 1));

    std::vector<double> centres_bin(centres_hz.size());
    for (std::size_t i = 0; i < centres_hz.size(); ++i) {
        centres_bin[i] = centres_hz[i] / bin_width;
    }

    // Build each triangle: rising from the left neighbour to the centre, then
    // falling to the right neighbour.
    for (std::size_t m = 0; m < n_mels_; ++m) {
        const double left   = centres_bin[m];
        const double centre = centres_bin[m + 1];
        const double right  = centres_bin[m + 2];

        for (std::size_t b = 0; b < n_fft_bins_; ++b) {
            const double x = static_cast<double>(b);
            double weight = 0.0;

            if (x >= left && x <= centre && centre > left) {
                weight = (x - left) / (centre - left);
            } else if (x > centre && x <= right && right > centre) {
                weight = (right - x) / (right - centre);
            }

            weights_[m * n_fft_bins_ + b] = static_cast<float>(weight);
        }
    }
}

void MelFilterbank::apply(const std::vector<float>& magnitudes,
                          std::vector<float>&       mel_energies) const {
    mel_energies.assign(n_mels_, 0.0F);

    const std::size_t bins = std::min(n_fft_bins_, magnitudes.size());

    for (std::size_t m = 0; m < n_mels_; ++m) {
        float sum = 0.0F;
        const float* row = weights_.data() + m * n_fft_bins_;
        for (std::size_t b = 0; b < bins; ++b) {
            sum += row[b] * magnitudes[b];
        }
        mel_energies[m] = sum;
    }
}

void MelFilterbank::apply_log(const std::vector<float>& magnitudes,
                              std::vector<float>&       log_mel) const {
    apply(magnitudes, log_mel);
    for (auto& v : log_mel) {
        v = std::log(v + kLogFloor);
    }
}

// ---------------------------------------------------------------------------
// Spectral descriptors
// ---------------------------------------------------------------------------
SpectralFeatures compute_features(const std::vector<float>& magnitudes,
                                  const std::vector<float>& prev_magnitudes,
                                  const std::vector<float>& samples,
                                  double                    sample_rate) {
    SpectralFeatures f;

    if (magnitudes.empty() || samples.empty()) {
        return f;
    }

    const std::size_t n_bins    = magnitudes.size();
    const double      bin_width = sample_rate / (2.0 * static_cast<double>(n_bins - 1));

    // ---- Loudness ---------------------------------------------------------
    double sum_sq = 0.0;
    for (const float s : samples) {
        sum_sq += static_cast<double>(s) * static_cast<double>(s);
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(samples.size()));
    f.rms_dbfs = static_cast<float>(20.0 * std::log10(std::max(rms, 1e-10)));

    // ---- Total energy, and the band splits --------------------------------
    double total       = 0.0;
    double vocal_band  = 0.0;   // 1-4 kHz: where vocal effort concentrates
    double high_band   = 0.0;   // >5 kHz: where glass lives
    double centroid_num = 0.0;

    for (std::size_t i = 0; i < n_bins; ++i) {
        const double mag = static_cast<double>(magnitudes[i]);
        const double hz  = static_cast<double>(i) * bin_width;

        total        += mag;
        centroid_num += mag * hz;

        if (hz >= 1000.0 && hz <= 4000.0) {
            vocal_band += mag;
        }
        if (hz >= 5000.0) {
            high_band += mag;
        }
    }

    if (total < 1e-9) {
        return f;  // silence: every ratio below would be a division by zero
    }

    f.centroid_hz      = static_cast<float>(centroid_num / total);
    f.vocal_band_ratio = static_cast<float>(vocal_band / total);
    f.high_band_ratio  = static_cast<float>(high_band / total);

    // ---- Bandwidth: spread around the centroid ----------------------------
    double variance = 0.0;
    for (std::size_t i = 0; i < n_bins; ++i) {
        const double hz = static_cast<double>(i) * bin_width;
        const double d  = hz - f.centroid_hz;
        variance += static_cast<double>(magnitudes[i]) * d * d;
    }
    f.bandwidth_hz = static_cast<float>(std::sqrt(variance / total));

    // ---- Rolloff: where 85% of the energy is below ------------------------
    const double target = total * 0.85;
    double running = 0.0;
    for (std::size_t i = 0; i < n_bins; ++i) {
        running += static_cast<double>(magnitudes[i]);
        if (running >= target) {
            f.rolloff_hz = static_cast<float>(static_cast<double>(i) * bin_width);
            break;
        }
    }

    // ---- Flux: how much changed since the last frame ----------------------
    // Only positive changes are counted (a "half-wave rectified" flux). Energy
    // appearing is an onset; energy fading is not, and counting both would make
    // the end of a sound look like the start of one.
    if (prev_magnitudes.size() == n_bins) {
        double flux = 0.0;
        for (std::size_t i = 0; i < n_bins; ++i) {
            const double d = static_cast<double>(magnitudes[i]) -
                             static_cast<double>(prev_magnitudes[i]);
            if (d > 0.0) {
                flux += d;
            }
        }
        f.flux = static_cast<float>(flux / total);
    }

    // ---- Zero crossing rate ------------------------------------------------
    std::size_t crossings = 0;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        if ((samples[i - 1] >= 0.0F) != (samples[i] >= 0.0F)) {
            ++crossings;
        }
    }
    f.zero_crossing_rate =
        static_cast<float>(crossings) / static_cast<float>(samples.size());

    // ---- Flatness: geometric mean over arithmetic mean ---------------------
    // Computed as exp(mean(log x)) / mean(x). Doing it in the log domain avoids
    // multiplying 257 small numbers together, which underflows to zero long
    // before it produces an answer.
    double log_sum = 0.0;
    for (std::size_t i = 0; i < n_bins; ++i) {
        log_sum += std::log(static_cast<double>(magnitudes[i]) + 1e-10);
    }
    const double geo_mean = std::exp(log_sum / static_cast<double>(n_bins));
    const double arith_mean = total / static_cast<double>(n_bins);
    f.flatness = static_cast<float>(std::clamp(geo_mean / arith_mean, 0.0, 1.0));

    return f;
}

}  // namespace argus::audio
