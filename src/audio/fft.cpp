#include "argus/audio/fft.hpp"

#include <cmath>
#include <stdexcept>

namespace argus::audio {
namespace {
constexpr double kPi = 3.14159265358979323846;
}

FFT::FFT(std::size_t n) : n_{n} {
    if (!is_power_of_two(n)) {
        throw std::invalid_argument{
            "FFT size must be a power of two, got " + std::to_string(n)};
    }

    // ---- Bit-reversal permutation ------------------------------------------
    //
    // The iterative FFT works bottom-up: it starts with n one-element
    // transforms and merges them in pairs. For that to line up with the
    // recursive even/odd split, the input has to be pre-shuffled into
    // bit-reversed index order. With n = 8: index 1 (001) swaps with index 4
    // (100), index 3 (011) swaps with index 6 (110), and so on.
    reverse_.resize(n);
    std::size_t bits = 0;
    while ((std::size_t{1} << bits) < n) {
        ++bits;
    }

    for (std::size_t i = 0; i < n; ++i) {
        std::size_t r = 0;
        for (std::size_t b = 0; b < bits; ++b) {
            if ((i & (std::size_t{1} << b)) != 0) {
                r |= std::size_t{1} << (bits - 1 - b);
            }
        }
        reverse_[i] = r;
    }

    // ---- Twiddle factors ---------------------------------------------------
    //
    // e^(-2πik/n) for k in [0, n/2). These are the complex numbers each
    // butterfly multiplies by; precomputing them turns n log n transcendental
    // function calls per transform into zero.
    twiddles_.resize(n / 2);
    for (std::size_t k = 0; k < n / 2; ++k) {
        const double angle = -2.0 * kPi * static_cast<double>(k) /
                             static_cast<double>(n);
        twiddles_[k] = std::complex<float>{static_cast<float>(std::cos(angle)),
                                           static_cast<float>(std::sin(angle))};
    }

    scratch_.resize(n);
}

void FFT::forward(const std::vector<float>&         input,
                  std::vector<std::complex<float>>& output) const {
    if (input.size() != n_) {
        throw std::invalid_argument{"FFT input size mismatch"};
    }

    output.resize(n_);

    // Load the real input into bit-reversed positions, imaginary part zero.
    for (std::size_t i = 0; i < n_; ++i) {
        output[reverse_[i]] = std::complex<float>{input[i], 0.0F};
    }

    // ---- Cooley-Tukey butterflies ------------------------------------------
    //
    // Merge pairs of transforms of length `len/2` into transforms of length
    // `len`, doubling until the whole array is one transform. Each merge is a
    // pass over all n elements, and there are log2(n) merges — hence n log n.
    //
    // The butterfly itself:
    //     a' = a + w*b
    //     b' = a - w*b
    // Computing w*b once and reusing it for both outputs is where the saving
    // comes from; the naive transform recomputes it.
    for (std::size_t len = 2; len <= n_; len <<= 1) {
        const std::size_t half = len / 2;
        const std::size_t step = n_ / len;  // stride into the twiddle table

        for (std::size_t start = 0; start < n_; start += len) {
            for (std::size_t k = 0; k < half; ++k) {
                const std::complex<float> w = twiddles_[k * step];

                const std::complex<float> a = output[start + k];
                const std::complex<float> b = output[start + k + half] * w;

                output[start + k]        = a + b;
                output[start + k + half] = a - b;
            }
        }
    }
}

void FFT::magnitude(const std::vector<float>& input,
                    std::vector<float>&       mags) const {
    forward(input, scratch_);

    const std::size_t bins = num_bins();
    mags.resize(bins);

    for (std::size_t i = 0; i < bins; ++i) {
        mags[i] = std::abs(scratch_[i]);
    }
}

std::vector<float> hann_window(std::size_t n) {
    std::vector<float> w(n);
    if (n == 1) {
        w[0] = 1.0F;
        return w;
    }

    // 0.5 * (1 - cos(2πi / (n-1))) — a raised cosine, zero at both ends.
    for (std::size_t i = 0; i < n; ++i) {
        const double angle = 2.0 * kPi * static_cast<double>(i) /
                             static_cast<double>(n - 1);
        w[i] = static_cast<float>(0.5 * (1.0 - std::cos(angle)));
    }
    return w;
}

void apply_window(std::vector<float>& samples, const std::vector<float>& window) {
    const std::size_t n = std::min(samples.size(), window.size());
    for (std::size_t i = 0; i < n; ++i) {
        samples[i] *= window[i];
    }
}

}  // namespace argus::audio
