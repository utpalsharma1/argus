// ---------------------------------------------------------------------------
// argus/audio/fft.hpp
//
// The Fast Fourier Transform, written from scratch.
//
// Plain English: a microphone gives you a stream of numbers describing how the
// air pressure wobbles over time. That tells you nothing directly useful — you
// cannot look at a wobble and say "scream". What you actually want to know is
// which *pitches* are present and how loudly. A scream is concentrated energy
// in a narrow high band; breaking glass is a burst of very high frequencies
// with a sharp attack; a door slam is a broadband thump with almost no
// sustain.
//
// The Fourier transform converts "pressure over time" into "energy at each
// frequency". The naive version compares the signal against every possible
// frequency one at a time, costing O(n²). The Fast Fourier Transform gets the
// identical answer in O(n log n) by noticing that the even-indexed and
// odd-indexed samples produce sub-problems that share almost all their work —
// classic divide and conquer.
//
// For our 512-sample window that is 262,144 operations versus about 4,600. It
// is the difference between audio being free and audio being unaffordable.
//
// WHY WRITE IT RATHER THAN LINK FFTW:
// It is 80 lines, it is exact, it removes a dependency, and it is a genuinely
// well-understood algorithm rather than a black box. FFTW would be faster on
// enormous transforms; at n=512 the difference is noise, and our audio branch
// is already under 2% of one core.
// ---------------------------------------------------------------------------
#pragma once

#include <complex>
#include <cstddef>
#include <vector>

namespace argus::audio {

class FFT {
public:
    /// @param n transform size. MUST be a power of two — the radix-2 algorithm
    ///          depends on being able to halve the problem exactly, every time.
    explicit FFT(std::size_t n);

    /// Transform a real-valued signal. `input` must have exactly n samples.
    /// Output has n complex bins; bins above n/2 mirror those below (a property
    /// of real input) so callers normally use only the first n/2 + 1.
    void forward(const std::vector<float>&         input,
                 std::vector<std::complex<float>>& output) const;

    /// Magnitude of each frequency bin — "how much energy at this pitch".
    /// Produces n/2 + 1 values, from DC up to the Nyquist frequency.
    void magnitude(const std::vector<float>& input, std::vector<float>& mags) const;

    [[nodiscard]] std::size_t size() const noexcept { return n_; }

    /// Number of useful bins for real input: n/2 + 1.
    [[nodiscard]] std::size_t num_bins() const noexcept { return n_ / 2 + 1; }

    /// Centre frequency of bin i, in Hz.
    [[nodiscard]] double bin_frequency(std::size_t i, double sample_rate) const {
        return static_cast<double>(i) * sample_rate / static_cast<double>(n_);
    }

private:
    std::size_t n_;

    /// Precomputed bit-reversal permutation. The algorithm needs the input in
    /// bit-reversed index order; computing that per call would cost more than
    /// the transform.
    std::vector<std::size_t> reverse_;

    /// Precomputed twiddle factors — the complex roots of unity the butterfly
    /// operations multiply by. Recomputing these with sin/cos every call would
    /// dominate the runtime.
    std::vector<std::complex<float>> twiddles_;

    /// Reused scratch buffer so a transform performs no allocation.
    mutable std::vector<std::complex<float>> scratch_;
};

/// A Hann window.
///
/// Chopping a continuous signal into fixed blocks creates artificial
/// discontinuities at the edges, and the transform reports those sharp edges as
/// energy spread across every frequency — "spectral leakage", which smears a
/// clean tone into mush. Tapering each block smoothly to zero at both ends
/// removes the discontinuity. Hann is the standard choice for audio analysis.
[[nodiscard]] std::vector<float> hann_window(std::size_t n);

/// Apply a window in place.
void apply_window(std::vector<float>& samples, const std::vector<float>& window);

/// Is n a power of two? Handy for validating config.
[[nodiscard]] constexpr bool is_power_of_two(std::size_t n) noexcept {
    return n != 0 && (n & (n - 1)) == 0;
}

}  // namespace argus::audio
