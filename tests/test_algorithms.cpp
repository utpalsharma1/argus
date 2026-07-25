// ---------------------------------------------------------------------------
// Tests for the algorithmic core: assignment, NMS, homography, FFT, polygons.
//
// These are the tests that justify the design decisions. In particular
// "hungarian beats greedy on the crossing case" is the entire argument for
// carrying an O(n^3) solver instead of a ten-line greedy loop, and it is a good
// thing to be able to run in front of somebody.
// ---------------------------------------------------------------------------
#include "test_framework.hpp"

#include <cmath>
#include <complex>
#include <stdexcept>
#include <string>
#include <vector>

#include "argus/audio/fft.hpp"
#include "argus/audio/mel.hpp"
#include "argus/core/config.hpp"
#include "argus/geometry/ground_plane.hpp"
#include "argus/temporal/rule_engine.hpp"
#include "argus/track/assignment.hpp"
#include "argus/vision/nms.hpp"

using namespace argus;

// ---------------------------------------------------------------------------
// Assignment
// ---------------------------------------------------------------------------
TEST("assignment: trivial 1x1") {
    const std::vector<std::vector<double>> cost{{5.0}};
    const auto a = track::solve_assignment(cost);
    CHECK_EQ(a.row_to_col[0], 0);
    CHECK_NEAR(a.total_cost, 5.0, 1e-9);
}

TEST("assignment: identity is chosen when the diagonal is cheapest") {
    const std::vector<std::vector<double>> cost{
        {1.0, 9.0, 9.0},
        {9.0, 1.0, 9.0},
        {9.0, 9.0, 1.0}};

    const auto a = track::solve_assignment(cost);
    CHECK_EQ(a.row_to_col[0], 0);
    CHECK_EQ(a.row_to_col[1], 1);
    CHECK_EQ(a.row_to_col[2], 2);
    CHECK_NEAR(a.total_cost, 3.0, 1e-9);
}

TEST("assignment: hungarian beats greedy on the crossing case") {
    // THE test that justifies the algorithm. Two people crossing paths.
    //
    //              det A   det B
    //     track 1   0.30    0.35
    //     track 2   0.32    0.90
    //
    // Greedy grabs the global minimum (0.30) first, forcing track 2 onto 0.90.
    // Total 1.20. The optimum is 0.35 + 0.32 = 0.67.
    //
    // In the real system, greedy's mistake means two people swap identities
    // mid-crossing — and everything computed from their histories afterwards,
    // every speed and every trajectory, is wrong.
    const std::vector<std::vector<double>> cost{
        {0.30, 0.35},
        {0.32, 0.90}};

    const auto optimal = track::solve_assignment(cost);
    const auto greedy  = track::solve_assignment_greedy(cost);

    CHECK_NEAR(optimal.total_cost, 0.67, 1e-9);
    CHECK_NEAR(greedy.total_cost, 1.20, 1e-9);
    CHECK_LT(optimal.total_cost, greedy.total_cost);

    // And confirm the optimal solution really is the crossed pairing.
    CHECK_EQ(optimal.row_to_col[0], 1);
    CHECK_EQ(optimal.row_to_col[1], 0);
}

TEST("assignment: more rows than columns leaves some rows unassigned") {
    const std::vector<std::vector<double>> cost{
        {1.0, 2.0},
        {3.0, 4.0},
        {5.0, 6.0}};

    const auto a = track::solve_assignment(cost);

    int assigned = 0;
    for (const int c : a.row_to_col) {
        if (c >= 0) {
            ++assigned;
        }
    }
    CHECK_EQ(assigned, 2);  // at most min(rows, cols)
}

TEST("assignment: more columns than rows assigns every row") {
    const std::vector<std::vector<double>> cost{
        {1.0, 2.0, 3.0},
        {4.0, 5.0, 6.0}};

    const auto a = track::solve_assignment(cost);
    CHECK(a.row_to_col[0] >= 0);
    CHECK(a.row_to_col[1] >= 0);
    CHECK(a.row_to_col[0] != a.row_to_col[1]);
}

TEST("assignment: never returns the same column twice") {
    // A stress test with random costs. Assigning one detection to two tracks
    // would duplicate a person, which is exactly the failure NMS and the
    // tracker exist to prevent.
    std::vector<std::vector<double>> cost(12, std::vector<double>(12));
    unsigned seed = 12345;
    for (auto& row : cost) {
        for (auto& c : row) {
            seed = seed * 1103515245U + 12345U;
            c = static_cast<double>((seed >> 16) % 1000) / 1000.0;
        }
    }

    const auto a = track::solve_assignment(cost);

    std::vector<bool> used(12, false);
    for (const int col : a.row_to_col) {
        if (col < 0) {
            continue;
        }
        CHECK(!used[static_cast<std::size_t>(col)]);
        used[static_cast<std::size_t>(col)] = true;
    }
}

TEST("assignment: forbidden pairs are avoided when an alternative exists") {
    const std::vector<std::vector<double>> cost{
        {track::kForbidden, 0.5},
        {0.4, track::kForbidden}};

    const auto a = track::solve_assignment(cost);
    CHECK_EQ(a.row_to_col[0], 1);
    CHECK_EQ(a.row_to_col[1], 0);
}

// ---------------------------------------------------------------------------
// NMS
// ---------------------------------------------------------------------------
TEST("nms: collapses duplicate boxes to the highest-scoring one") {
    std::vector<Detection> dets;
    dets.push_back(Detection{BBox{10, 10, 100, 200}, 0.90F, ObjectClass::Person});
    dets.push_back(Detection{BBox{12, 12, 100, 200}, 0.85F, ObjectClass::Person});
    dets.push_back(Detection{BBox{ 8,  9, 100, 200}, 0.80F, ObjectClass::Person});

    const auto kept = vision::nms(dets, 0.45F);

    CHECK_EQ(kept.size(), std::size_t{1});
    CHECK_NEAR(kept[0].score, 0.90, 1e-5);
}

TEST("nms: keeps genuinely separate people") {
    std::vector<Detection> dets;
    dets.push_back(Detection{BBox{  0, 0, 50, 150}, 0.9F, ObjectClass::Person});
    dets.push_back(Detection{BBox{300, 0, 50, 150}, 0.8F, ObjectClass::Person});
    dets.push_back(Detection{BBox{600, 0, 50, 150}, 0.7F, ObjectClass::Person});

    const auto kept = vision::nms(dets, 0.45F);
    CHECK_EQ(kept.size(), std::size_t{3});
}

TEST("nms: per-class keeps an overlapping person and backpack") {
    // A person wearing a backpack legitimately produces two heavily overlapping
    // boxes of different classes. Class-agnostic NMS would delete one.
    std::vector<Detection> dets;
    dets.push_back(Detection{BBox{10, 10, 60, 180}, 0.90F, ObjectClass::Person});
    dets.push_back(Detection{BBox{15, 30, 50, 60},  0.70F, ObjectClass::Backpack});

    const auto agnostic = vision::nms(dets, 0.45F);
    const auto by_class = vision::nms_per_class(dets, 0.45F);

    CHECK_EQ(by_class.size(), std::size_t{2});
    CHECK(agnostic.size() <= by_class.size());
}

TEST("nms: output is sorted by descending confidence") {
    std::vector<Detection> dets;
    for (int i = 0; i < 10; ++i) {
        dets.push_back(Detection{BBox{static_cast<float>(i * 200), 0, 50, 150},
                                 0.1F * static_cast<float>(i + 1),
                                 ObjectClass::Person});
    }

    const auto kept = vision::nms(dets, 0.45F);
    for (std::size_t i = 1; i < kept.size(); ++i) {
        CHECK(kept[i - 1].score >= kept[i].score);
    }
}

TEST("nms: empty input is handled") {
    const auto kept = vision::nms({}, 0.45F);
    CHECK(kept.empty());
}

// ---------------------------------------------------------------------------
// Ground plane
// ---------------------------------------------------------------------------
namespace {

/// A synthetic camera looking at a 4m x 3m floor patch. The image points are a
/// plausible trapezoid — wider at the bottom (near the camera), narrower at the
/// top (far away), which is what perspective does.
GroundPlaneConfig make_test_calibration() {
    GroundPlaneConfig cfg;
    cfg.enabled = true;
    cfg.correspondences = {
        {PixelPoint{250, 200}, GroundPoint{0.0, 3.0}},   // far-left
        {PixelPoint{390, 200}, GroundPoint{4.0, 3.0}},   // far-right
        {PixelPoint{560, 440}, GroundPoint{4.0, 0.0}},   // near-right
        {PixelPoint{ 80, 440}, GroundPoint{0.0, 0.0}},   // near-left
    };
    return cfg;
}

}  // namespace

TEST("ground plane: calibrates and reproduces its own control points") {
    geometry::GroundPlane plane{make_test_calibration()};
    CHECK(plane.calibrated());

    // With exactly four points the homography is exact, so reprojection error
    // should be essentially zero.
    CHECK_LT(plane.reprojection_error_m(), 0.001);
}

TEST("ground plane: maps corners to the stated world coordinates") {
    geometry::GroundPlane plane{make_test_calibration()};

    const auto near_left = plane.to_ground(PixelPoint{80, 440});
    CHECK(near_left.has_value());
    CHECK_NEAR(near_left->x, 0.0, 0.01);
    CHECK_NEAR(near_left->y, 0.0, 0.01);

    const auto far_right = plane.to_ground(PixelPoint{390, 200});
    CHECK(far_right.has_value());
    CHECK_NEAR(far_right->x, 4.0, 0.01);
    CHECK_NEAR(far_right->y, 3.0, 0.01);
}

TEST("ground plane: image <-> ground round-trips") {
    geometry::GroundPlane plane{make_test_calibration()};

    const PixelPoint original{320, 320};
    const auto ground = plane.to_ground(original);
    CHECK(ground.has_value());

    const auto back = plane.to_image(*ground);
    CHECK(back.has_value());
    CHECK_NEAR(back->x, original.x, 0.5);
    CHECK_NEAR(back->y, original.y, 0.5);
}

TEST("ground plane: the same pixel distance means different real distances") {
    // THE point of the whole ground-plane layer. A 60-pixel horizontal gap near
    // the camera spans far fewer real metres than the same 60 pixels far away.
    geometry::GroundPlane plane{make_test_calibration()};

    const auto near_gap = plane.distance_m(PixelPoint{200, 430},
                                           PixelPoint{260, 430});
    const auto far_gap  = plane.distance_m(PixelPoint{280, 210},
                                           PixelPoint{340, 210});

    CHECK(near_gap.has_value());
    CHECK(far_gap.has_value());

    // Far away, 60 pixels covers much more ground.
    CHECK_GT(*far_gap, *near_gap * 1.5);
}

TEST("ground plane: rejects points beyond the horizon instead of guessing") {
    geometry::GroundPlane plane{make_test_calibration()};

    // Far above the calibrated region is past the vanishing point, where the
    // maths is numerically meaningless. Returning nullopt is the honest answer;
    // returning a confident huge number is the bug.
    const auto bad = plane.to_ground(PixelPoint{320, -5000});
    CHECK(!bad.has_value());
}

TEST("ground plane: uncalibrated falls back to height-based scale") {
    GroundPlaneConfig cfg;  // disabled by default
    geometry::GroundPlane plane{cfg};

    CHECK(!plane.calibrated());

    // A 1.70 m person occupying 170 pixels means 1 pixel = 1 cm.
    const double m_per_px = plane.metres_per_pixel_from_height(170.0F);
    CHECK_NEAR(m_per_px, 0.01, 1e-6);
}

TEST("ground plane: refuses collinear calibration points") {
    GroundPlaneConfig cfg;
    cfg.enabled = true;
    cfg.correspondences = {
        {PixelPoint{100, 100}, GroundPoint{0.0, 0.0}},
        {PixelPoint{200, 100}, GroundPoint{1.0, 0.0}},
        {PixelPoint{300, 100}, GroundPoint{2.0, 0.0}},
        {PixelPoint{400, 100}, GroundPoint{3.0, 0.0}},
    };

    geometry::GroundPlane plane{cfg};
    CHECK(!plane.calibrated());
}

// ---------------------------------------------------------------------------
// Point in polygon
// ---------------------------------------------------------------------------
TEST("polygon: inside and outside a square") {
    const std::vector<PixelPoint> square{
        {0, 0}, {100, 0}, {100, 100}, {0, 100}};

    CHECK(temporal::point_in_polygon(PixelPoint{50, 50}, square));
    CHECK(!temporal::point_in_polygon(PixelPoint{150, 50}, square));
    CHECK(!temporal::point_in_polygon(PixelPoint{50, 150}, square));
    CHECK(!temporal::point_in_polygon(PixelPoint{-10, 50}, square));
}

TEST("polygon: concave shape is handled correctly") {
    // An L-shape. The notch is the part naive implementations get wrong.
    const std::vector<PixelPoint> l_shape{
        {0, 0}, {100, 0}, {100, 40}, {40, 40}, {40, 100}, {0, 100}};

    CHECK(temporal::point_in_polygon(PixelPoint{20, 20}, l_shape));   // in the corner
    CHECK(temporal::point_in_polygon(PixelPoint{80, 20}, l_shape));   // in the arm
    CHECK(!temporal::point_in_polygon(PixelPoint{80, 80}, l_shape));  // in the notch
}

TEST("polygon: degenerate polygons contain nothing") {
    CHECK(!temporal::point_in_polygon(PixelPoint{0, 0}, {}));
    CHECK(!temporal::point_in_polygon(PixelPoint{0, 0}, {{0, 0}, {1, 1}}));
}

TEST("zone schedule: wrap-around windows work across midnight") {
    ZoneConfig z;
    z.active_from_hour = 22;
    z.active_to_hour   = 6;

    CHECK(temporal::zone_active_at_hour(z, 23));
    CHECK(temporal::zone_active_at_hour(z, 2));
    CHECK(temporal::zone_active_at_hour(z, 5));
    CHECK(!temporal::zone_active_at_hour(z, 12));
    CHECK(!temporal::zone_active_at_hour(z, 6));
}

TEST("zone schedule: ordinary daytime window") {
    ZoneConfig z;
    z.active_from_hour = 9;
    z.active_to_hour   = 17;

    CHECK(temporal::zone_active_at_hour(z, 12));
    CHECK(!temporal::zone_active_at_hour(z, 3));
    CHECK(!temporal::zone_active_at_hour(z, 20));
}

// ---------------------------------------------------------------------------
// FFT
// ---------------------------------------------------------------------------
TEST("fft: rejects non-power-of-two sizes") {
    bool threw = false;
    try {
        const audio::FFT fft{100};
        (void)fft;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

TEST("fft: a pure sine puts its energy in exactly one bin") {
    // The definitive correctness test. Feed a sinusoid at exactly a bin centre
    // and all the energy must land in that bin.
    constexpr std::size_t n = 256;
    constexpr double sample_rate = 16000.0;
    constexpr std::size_t target_bin = 32;

    const double freq = static_cast<double>(target_bin) * sample_rate /
                        static_cast<double>(n);

    std::vector<float> signal(n);
    for (std::size_t i = 0; i < n; ++i) {
        signal[i] = static_cast<float>(
            std::sin(2.0 * 3.14159265358979323846 * freq *
                     static_cast<double>(i) / sample_rate));
    }

    const audio::FFT fft{n};
    std::vector<float> mags;
    fft.magnitude(signal, mags);

    std::size_t peak = 0;
    for (std::size_t i = 1; i < mags.size(); ++i) {
        if (mags[i] > mags[peak]) {
            peak = i;
        }
    }

    CHECK_EQ(peak, target_bin);

    // And the peak should dominate its neighbours by a wide margin.
    CHECK_GT(mags[peak], mags[peak - 1] * 10.0F);
    CHECK_GT(mags[peak], mags[peak + 1] * 10.0F);
}

TEST("fft: DC signal lands entirely in bin 0") {
    constexpr std::size_t n = 64;
    const std::vector<float> constant(n, 1.0F);

    const audio::FFT fft{n};
    std::vector<float> mags;
    fft.magnitude(constant, mags);

    CHECK_NEAR(mags[0], static_cast<double>(n), 1e-2);
    for (std::size_t i = 1; i < mags.size(); ++i) {
        CHECK_LT(mags[i], 1e-2F);
    }
}

TEST("fft: bin frequency mapping is correct") {
    const audio::FFT fft{512};
    CHECK_NEAR(fft.bin_frequency(0, 16000.0), 0.0, 1e-9);
    CHECK_NEAR(fft.bin_frequency(256, 16000.0), 8000.0, 1e-6);  // Nyquist
    CHECK_EQ(fft.num_bins(), std::size_t{257});
}

TEST("hann window: tapers to zero at both ends") {
    const auto w = audio::hann_window(64);
    CHECK_NEAR(w.front(), 0.0, 1e-6);
    CHECK_NEAR(w.back(), 0.0, 1e-6);
    CHECK_NEAR(w[32], 1.0, 0.01);  // peaks in the middle
}

// ---------------------------------------------------------------------------
// Mel scale
// ---------------------------------------------------------------------------
TEST("mel: hz <-> mel round-trips") {
    for (const double hz : {100.0, 440.0, 1000.0, 4000.0, 8000.0}) {
        CHECK_NEAR(audio::mel_to_hz(audio::hz_to_mel(hz)), hz, 0.01);
    }
}

TEST("mel: the scale compresses high frequencies") {
    // Perceptually, 100->200 Hz is a much bigger jump than 5000->5100 Hz. The
    // mel scale must reflect that, and it is why we use it at all.
    const double low_gap  = audio::hz_to_mel(200.0)  - audio::hz_to_mel(100.0);
    const double high_gap = audio::hz_to_mel(5100.0) - audio::hz_to_mel(5000.0);
    CHECK_GT(low_gap, high_gap * 5.0);
}

TEST("mel filterbank: produces the requested number of bands") {
    const audio::MelFilterbank bank{40, 257, 16000.0};

    const std::vector<float> mags(257, 1.0F);
    std::vector<float> out;
    bank.apply(mags, out);

    CHECK_EQ(out.size(), std::size_t{40});
    for (const float v : out) {
        CHECK_GT(v, 0.0F);
    }
}
