// ---------------------------------------------------------------------------
// argus_bench — the measurement harness.
//
// The reason this binary exists: performance claims are worthless unless you
// can reproduce them on demand. Everything Argus says about itself — latency
// per stage, how many cameras fit on this CPU, what the cascade actually saves
// — comes out of here, on the machine in front of you, with the numbers written
// to a file you can diff against last week's.
//
// THREE MODES
//
//   --micro     Time each stage in isolation on a fixed synthetic input.
//               Answers "how long does one detection take?" with no other
//               moving parts. This is the number to quote for the model.
//
//   --scale     Run the full pipeline with 1, 2, 4, 8 ... copies of a video and
//               report where throughput stops keeping up. Answers "how many
//               cameras does this machine support?" — the number that decides
//               whether the project is a demo or a product.
//
//   --e2e       Full pipeline on a single stream, reporting the per-stage
//               latency breakdown. Answers "where does the time actually go?"
//
// Real-time file pacing is DISABLED here on purpose. Everywhere else, a file is
// played at its natural frame rate so the system experiences realistic
// pressure. Here we want to know the ceiling, so we feed frames as fast as the
// machine can take them.
// ---------------------------------------------------------------------------
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/imgproc.hpp>

#include "argus/audio/fft.hpp"
#include "argus/audio/mel.hpp"
#include "argus/core/config.hpp"
#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"
#include "argus/geometry/ground_plane.hpp"
#include "argus/pipeline/pipeline.hpp"
#include "argus/track/assignment.hpp"
#include "argus/vision/detector.hpp"
#include "argus/vision/motion_gate.hpp"
#include "argus/vision/nms.hpp"
#include "argus/vision/pose_estimator.hpp"

using namespace argus;

namespace {

void print_usage() {
    std::cout << R"(
argus_bench — measurement harness

USAGE
    argus_bench --micro [-c config]
    argus_bench --scale VIDEO [-c config] [--max N] [--seconds N]
    argus_bench --e2e   VIDEO [-c config] [--seconds N]

OPTIONS
    -c, --config PATH   configuration (default: config/argus.json)
        --seconds N     duration of each run (default: 20)
        --max N         highest stream count for --scale (default: 8)
        --json PATH     also write results as JSON
    -h, --help          this message

)" << std::flush;
}

std::string fmt(double v, int prec = 2) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(prec) << v;
    return oss.str();
}

/// A deterministic test image with enough structure that the detector and the
/// motion gate do realistic amounts of work. A blank frame would make every
/// stage look artificially fast.
cv::Mat synthetic_frame(int w, int h, int seed) {
    cv::Mat img(h, w, CV_8UC3, cv::Scalar{40, 45, 50});

    cv::RNG rng(static_cast<std::uint64_t>(seed));
    for (int i = 0; i < 40; ++i) {
        const cv::Point p1{rng.uniform(0, w), rng.uniform(0, h)};
        const cv::Point p2{rng.uniform(0, w), rng.uniform(0, h)};
        cv::line(img, p1, p2, cv::Scalar{rng.uniform(60, 200), rng.uniform(60, 200),
                                        rng.uniform(60, 200)}, 2);
    }
    // Person-shaped rectangles, so the detector has plausible candidates.
    for (int i = 0; i < 4; ++i) {
        const int x = rng.uniform(0, std::max(1, w - 80));
        const int y = rng.uniform(0, std::max(1, h - 180));
        cv::rectangle(img, cv::Rect{x, y, 60, 160},
                      cv::Scalar{180, 170, 160}, cv::FILLED);
    }
    return img;
}

// ---------------------------------------------------------------------------
// Microbenchmarks
// ---------------------------------------------------------------------------
void run_micro(const Config& cfg) {
    std::cout << "\n  MICROBENCHMARKS — each stage in isolation\n";
    std::cout << "  " << std::string(72, '=') << "\n\n";

    constexpr int kWarmup = 5;
    constexpr int kIters  = 50;

    const cv::Mat frame = synthetic_frame(1280, 720, 42);

    // ---- Motion gate -------------------------------------------------------
    //
    // Measured at TWO input resolutions, because the answer depends entirely on
    // which one you use and it is easy to quote the wrong one.
    //
    // In the real pipeline the gate never sees a full-resolution frame: the
    // ingest layer has already downscaled to `analysis_width` before anything
    // downstream runs. So 640x360 is the honest operational number. The
    // 1280x720 figure is what you would pay with `analysis_width` disabled, and
    // it is worth printing because the gap between them is the value of that
    // one config setting, stated as a measurement.
    {
        struct Case {
            const char* label;
            int         w;
            int         h;
        };
        const Case cases[] = {{"motion gate @640x360 ", 640, 360},
                              {"motion gate @1280x720", 1280, 720}};

        for (const auto& c : cases) {
            const cv::Mat input = synthetic_frame(c.w, c.h, 42);

            vision::MotionGate gate{cfg.motion};
            Frame f;
            f.bgr = input;

            for (int i = 0; i < kWarmup; ++i) {
                f.captured_at = Clock::now();
                (void)gate.check(f);
            }

            std::vector<double> times;
            for (int i = 0; i < kIters * 4; ++i) {
                f.captured_at = Clock::now();
                const auto t0 = Clock::now();
                (void)gate.check(f);
                times.push_back(ms_since(t0));
            }
            std::sort(times.begin(), times.end());

            std::cout << "  " << c.label << "  " << fmt(times[times.size() / 2], 3)
                      << " ms median   (-> " << cfg.motion.width << "x"
                      << cfg.motion.height << ")\n";
        }

        // Per-stage breakdown, so a regression here is immediately localised.
        for (const char* stage : {"vision.motion_gate.shrink",
                                  "vision.motion_gate.blur",
                                  "vision.motion_gate.diff"}) {
            const auto s = metrics::histogram(stage).snapshot();
            if (s.count > 0) {
                std::cout << "      " << std::left << std::setw(30) << stage
                          << std::right << fmt(s.p50, 3) << " ms p50\n";
            }
        }
    }

    // ---- Detector ----------------------------------------------------------
    try {
        vision::Detector det{cfg.detector, cfg.system.inference_threads};

        for (int i = 0; i < kWarmup; ++i) {
            (void)det.detect(frame);
        }

        std::vector<double> times;
        for (int i = 0; i < kIters; ++i) {
            const auto t0 = Clock::now();
            (void)det.detect(frame);
            times.push_back(ms_since(t0));
        }
        std::sort(times.begin(), times.end());

        const double median = times[times.size() / 2];
        std::cout << "  detector         " << fmt(median) << " ms median   ("
                  << cfg.detector.input_size << "px, "
                  << cfg.system.inference_threads << " threads)\n";
        std::cout << "                   p90 " << fmt(times[times.size() * 9 / 10])
                  << "   max " << fmt(times.back()) << "\n";
        std::cout << "                   -> " << fmt(1000.0 / median, 1)
                  << " inferences/sec on one engine\n";
    } catch (const std::exception& e) {
        std::cout << "  detector         SKIPPED (" << e.what() << ")\n";
    }

    // ---- Pose --------------------------------------------------------------
    if (cfg.pose.enabled) {
        try {
            vision::PoseEstimator pose{cfg.pose, cfg.system.inference_threads};

            for (int i = 0; i < kWarmup; ++i) {
                (void)pose.estimate(frame);
            }

            std::vector<double> times;
            for (int i = 0; i < kIters; ++i) {
                const auto t0 = Clock::now();
                (void)pose.estimate(frame);
                times.push_back(ms_since(t0));
            }
            std::sort(times.begin(), times.end());
            std::cout << "  pose estimator   " << fmt(times[times.size() / 2])
                      << " ms median   (" << cfg.pose.input_size << "px)\n";
        } catch (const std::exception& e) {
            std::cout << "  pose estimator   SKIPPED (" << e.what() << ")\n";
        }
    }

    // ---- NMS ---------------------------------------------------------------
    {
        std::vector<Detection> dets;
        cv::RNG rng(7);
        for (int i = 0; i < 200; ++i) {
            Detection d;
            d.box = BBox{static_cast<float>(rng.uniform(0, 1200)),
                         static_cast<float>(rng.uniform(0, 600)),
                         static_cast<float>(rng.uniform(30, 120)),
                         static_cast<float>(rng.uniform(60, 200))};
            d.score = rng.uniform(0.3F, 1.0F);
            d.cls   = ObjectClass::Person;
            dets.push_back(d);
        }

        std::vector<double> times;
        for (int i = 0; i < 1000; ++i) {
            const auto t0 = Clock::now();
            (void)vision::nms(dets, 0.45F);
            times.push_back(ms_since(t0));
        }
        std::sort(times.begin(), times.end());
        std::cout << "  NMS (200 boxes)  " << fmt(times[times.size() / 2], 3)
                  << " ms median\n";
    }

    // ---- Hungarian assignment ----------------------------------------------
    {
        for (const std::size_t n : {5U, 10U, 20U, 40U}) {
            std::vector<std::vector<double>> cost(n, std::vector<double>(n));
            cv::RNG rng(11);
            for (auto& row : cost) {
                for (auto& c : row) {
                    c = rng.uniform(0.0, 1.0);
                }
            }

            std::vector<double> times;
            for (int i = 0; i < 500; ++i) {
                const auto t0 = Clock::now();
                (void)track::solve_assignment(cost);
                times.push_back(ms_since(t0));
            }
            std::sort(times.begin(), times.end());
            std::cout << "  hungarian " << std::setw(2) << n << "x" << n
                      << "     " << fmt(times[times.size() / 2], 4) << " ms median\n";
        }
    }

    // ---- Audio -------------------------------------------------------------
    {
        audio::FFT fft{static_cast<std::size_t>(cfg.audio.frame_size)};
        audio::MelFilterbank mel{static_cast<std::size_t>(cfg.audio.n_mels),
                                 static_cast<std::size_t>(cfg.audio.frame_size) / 2 + 1,
                                 static_cast<double>(cfg.audio.sample_rate)};

        std::vector<float> samples(static_cast<std::size_t>(cfg.audio.frame_size));
        for (std::size_t i = 0; i < samples.size(); ++i) {
            samples[i] = static_cast<float>(
                0.5 * std::sin(2.0 * 3.14159 * 440.0 * static_cast<double>(i) /
                               cfg.audio.sample_rate));
        }

        std::vector<float> mags;
        std::vector<float> mels;

        std::vector<double> times;
        for (int i = 0; i < 2000; ++i) {
            const auto t0 = Clock::now();
            fft.magnitude(samples, mags);
            mel.apply_log(mags, mels);
            times.push_back(ms_since(t0));
        }
        std::sort(times.begin(), times.end());

        const double per_frame = times[times.size() / 2];
        // Each analysis frame advances by hop_size samples, so this is how many
        // frames one second of audio produces.
        const double frames_per_sec =
            static_cast<double>(cfg.audio.sample_rate) /
            static_cast<double>(cfg.audio.hop_size);

        std::cout << "  FFT + mel        " << fmt(per_frame, 4) << " ms/frame\n";
        std::cout << "                   -> "
                  << fmt(per_frame * frames_per_sec / 10.0, 3)
                  << "% of one core per audio stream\n";
    }

    std::cout << "\n";
}

// ---------------------------------------------------------------------------
// End-to-end and scaling
// ---------------------------------------------------------------------------
struct RunResult {
    int    streams{0};
    double duration_s{0.0};
    double frames_analysed{0.0};
    double fps_total{0.0};
    double fps_per_stream{0.0};
    double e2e_p50{0.0};
    double e2e_p90{0.0};
    double e2e_p99{0.0};
    double detect_p50{0.0};
    double drop_rate{0.0};
    double gate_pass_rate{0.0};
};

RunResult run_pipeline(Config cfg, const std::string& video, int n_streams,
                       int seconds) {
    metrics::Registry::instance().reset_all();

    // Build n identical streams from the same file.
    cfg.streams.clear();
    for (int i = 0; i < n_streams; ++i) {
        StreamConfig s;
        s.id                     = static_cast<StreamId>(i);
        s.name                   = "bench" + std::to_string(i);
        s.url                    = video;
        s.enabled                = true;
        s.audio_enabled          = cfg.audio.enabled;
        // The whole point of the benchmark: measure the ceiling, not the
        // recording's own frame rate.
        s.realtime_file_playback = false;
        cfg.streams.push_back(s);
    }

    // Alerts would add network time to a CPU measurement.
    cfg.alert.telegram_enabled = false;
    cfg.alert.console_enabled  = false;
    cfg.alert.clips_enabled    = false;
    cfg.alert.webhook_url.clear();
    cfg.system.stats_interval_s = 0;

    pipeline::Pipeline pipe{std::move(cfg)};

    const auto t0 = Clock::now();
    pipe.start();
    std::this_thread::sleep_for(std::chrono::seconds{seconds});

    const auto snaps = pipe.snapshots();
    const double elapsed = ms_since(t0) / 1000.0;

    pipe.stop();

    RunResult r;
    r.streams    = n_streams;
    r.duration_s = elapsed;

    std::uint64_t analysed = 0;
    std::uint64_t dropped  = 0;
    double gate_sum = 0.0;
    for (const auto& s : snaps) {
        analysed += s.frames_analysed;
        dropped  += s.frames_dropped;
        gate_sum += s.motion_pass_rate;
    }

    r.frames_analysed = static_cast<double>(analysed);
    r.fps_total       = static_cast<double>(analysed) / std::max(0.1, elapsed);
    r.fps_per_stream  = r.fps_total / std::max(1, n_streams);
    r.drop_rate = (analysed + dropped) > 0
                      ? static_cast<double>(dropped) /
                            static_cast<double>(analysed + dropped)
                      : 0.0;
    r.gate_pass_rate = snaps.empty() ? 0.0 : gate_sum / static_cast<double>(snaps.size());

    const auto e2e = metrics::histogram("pipeline.end_to_end").snapshot();
    r.e2e_p50 = e2e.p50;
    r.e2e_p90 = e2e.p90;
    r.e2e_p99 = e2e.p99;

    r.detect_p50 = metrics::histogram("vision.detect.total").snapshot().p50;

    return r;
}

void print_result_header() {
    std::cout << "  " << std::right
              << std::setw(8)  << "streams"
              << std::setw(11) << "fps total"
              << std::setw(12) << "fps/stream"
              << std::setw(10) << "e2e p50"
              << std::setw(10) << "e2e p90"
              << std::setw(10) << "e2e p99"
              << std::setw(11) << "detect p50"
              << std::setw(9)  << "drop%"
              << std::setw(9)  << "gate%" << "\n";
    std::cout << "  " << std::string(90, '-') << "\n";
}

void print_result(const RunResult& r) {
    std::cout << "  " << std::right
              << std::setw(8)  << r.streams
              << std::setw(11) << fmt(r.fps_total, 1)
              << std::setw(12) << fmt(r.fps_per_stream, 1)
              << std::setw(10) << fmt(r.e2e_p50)
              << std::setw(10) << fmt(r.e2e_p90)
              << std::setw(10) << fmt(r.e2e_p99)
              << std::setw(11) << fmt(r.detect_p50)
              << std::setw(9)  << fmt(r.drop_rate * 100.0, 1)
              << std::setw(9)  << fmt(r.gate_pass_rate * 100.0, 1) << "\n"
              << std::flush;
}

}  // namespace

int main(int argc, char** argv) {
    std::string config_path = "config/argus.json";
    std::string video;
    std::string json_out;
    std::string mode;
    int seconds = 20;
    int max_streams = 8;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: " << arg << " needs a value\n";
                std::exit(2);
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        }
        if (arg == "--micro") {
            mode = "micro";
        } else if (arg == "--scale") {
            mode  = "scale";
            video = next();
        } else if (arg == "--e2e") {
            mode  = "e2e";
            video = next();
        } else if (arg == "-c" || arg == "--config") {
            config_path = next();
        } else if (arg == "--seconds") {
            seconds = std::atoi(next().c_str());
        } else if (arg == "--max") {
            max_streams = std::atoi(next().c_str());
        } else if (arg == "--json") {
            json_out = next();
        } else {
            std::cerr << "error: unknown option '" << arg << "'\n";
            return 2;
        }
    }

    if (mode.empty()) {
        print_usage();
        return 2;
    }

    log::set_level(log::Level::Warn);  // benchmark output should be the output

    Config cfg;
    try {
        cfg = Config::load(config_path);
    } catch (const std::exception& e) {
        std::cerr << "error loading config: " << e.what() << "\n";
        return 1;
    }

    std::cout << "\n  Argus benchmark\n";
    std::cout << "  config: " << config_path << "\n";
    if (!video.empty()) {
        std::cout << "  video : " << video << "\n";
    }
    std::cout << "  cores : " << std::thread::hardware_concurrency() << "\n";

    std::vector<RunResult> results;

    try {
        if (mode == "micro") {
            run_micro(cfg);
        } else if (mode == "e2e") {
            std::cout << "\n  END-TO-END — single stream, full pipeline\n";
            std::cout << "  " << std::string(90, '=') << "\n\n";
            print_result_header();
            const auto r = run_pipeline(cfg, video, 1, seconds);
            print_result(r);
            results.push_back(r);

            std::cout << metrics::Registry::instance().render_text();
        } else if (mode == "scale") {
            std::cout << "\n  SCALING — how many cameras fit on this machine\n";
            std::cout << "  " << std::string(90, '=') << "\n\n";
            print_result_header();

            for (int n = 1; n <= max_streams; n *= 2) {
                const auto r = run_pipeline(cfg, video, n, seconds);
                print_result(r);
                results.push_back(r);
            }

            std::cout << "\n  Interpretation:\n";
            std::cout << "    fps/stream holding steady  -> headroom remains\n";
            std::cout << "    fps/stream falling         -> saturated\n";
            std::cout << "    drop% climbing             -> past capacity;\n"
                         "                                  the drop policy is\n"
                         "                                  protecting freshness\n";
        }
    } catch (const std::exception& e) {
        std::cerr << "\nbenchmark failed: " << e.what() << "\n";
        return 1;
    }

    if (!json_out.empty() && !results.empty()) {
        std::ofstream out{json_out};
        out << "[\n";
        for (std::size_t i = 0; i < results.size(); ++i) {
            const auto& r = results[i];
            out << "  {\"streams\": " << r.streams
                << ", \"fps_total\": " << r.fps_total
                << ", \"fps_per_stream\": " << r.fps_per_stream
                << ", \"e2e_p50_ms\": " << r.e2e_p50
                << ", \"e2e_p90_ms\": " << r.e2e_p90
                << ", \"e2e_p99_ms\": " << r.e2e_p99
                << ", \"detect_p50_ms\": " << r.detect_p50
                << ", \"drop_rate\": " << r.drop_rate
                << ", \"gate_pass_rate\": " << r.gate_pass_rate << "}"
                << (i + 1 < results.size() ? "," : "") << "\n";
        }
        out << "]\n";
        std::cout << "\n  results written to " << json_out << "\n";
    }

    std::cout << "\n";
    return 0;
}
