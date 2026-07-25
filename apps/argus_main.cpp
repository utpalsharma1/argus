// ---------------------------------------------------------------------------
// argus — on-device multi-camera threat perception
//
// Entry point: parse arguments, load and validate configuration, build the
// pipeline, run until interrupted, shut down cleanly.
// ---------------------------------------------------------------------------
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "argus/core/config.hpp"
#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"
#include "argus/pipeline/pipeline.hpp"

namespace {

/// The pipeline instance the signal handler needs to reach.
///
/// A signal handler may only touch objects of type volatile sig_atomic_t and
/// call async-signal-safe functions. So the handler does nothing but set a
/// flag; main() polls it. Calling into the pipeline from the handler directly
/// would be undefined behaviour that works fine right up until it deadlocks
/// during shutdown.
volatile std::sig_atomic_t g_stop_requested = 0;

extern "C" void signal_handler(int) { g_stop_requested = 1; }

void print_usage() {
    std::cout << R"(
argus — on-device multi-camera threat perception

USAGE
    argus [options]

OPTIONS
    -c, --config PATH     configuration file (default: config/argus.json)
    -l, --log-level LVL   trace | debug | info | warn | error   (default: info)
        --log-file PATH   also write logs to this file
    -v, --viewer          show annotated video windows (needs a display)
        --dump-config     print the effective configuration and exit
        --validate        check the configuration and exit
        --stats N         print the status table every N seconds (0 = off)
    -h, --help            this message
        --version         version information

ENVIRONMENT
    ARGUS_TELEGRAM_TOKEN     bot token, overrides the config file
    ARGUS_TELEGRAM_CHAT_ID   destination chat id

EXAMPLES
    argus -c config/argus.json --viewer
    argus --validate -c config/argus.json
    ARGUS_TELEGRAM_TOKEN=... argus -c config/argus.json

)" << std::flush;
}

void print_banner(const argus::Config& cfg,
                  const argus::pipeline::Pipeline& pipeline) {
    std::cout << R"(
    _
   / \   _ __ __ _ _   _ ___
  / _ \ | '__/ _` | | | / __|
 / ___ \| | | (_| | |_| \__ \
/_/   \_\_|  \__, |\__,_|___/
             |___/
 on-device multi-camera threat perception
)" << "\n";

    std::cout << "  streams   : " << cfg.streams.size() << "\n";
    for (const auto& s : cfg.streams) {
        std::cout << "              [" << s.id << "] " << s.name << "  "
                  << s.url << (s.enabled ? "" : "  (disabled)") << "\n";
    }
    std::cout << "  cascade   : motion gate -> detector"
              << (cfg.pose.enabled ? " -> pose" : "") << "\n";
    std::cout << "  audio     : " << (cfg.audio.enabled ? "enabled" : "disabled")
              << "\n";
    std::cout << "  alerting  : raise>=" << cfg.fusion.raise_threshold
              << "  clear<" << cfg.fusion.clear_threshold
              << "  cooldown " << cfg.fusion.cooldown_s << "s\n";
    std::cout << "  pre-roll  : " << cfg.alert.preroll_s << "s\n";
    std::cout << "  inference : " << pipeline.config().system.inference_workers
              << " engine(s) x " << cfg.system.inference_threads << " thread(s)\n";
    std::cout << "\n" << std::flush;
}

}  // namespace

int main(int argc, char** argv) {
    std::string config_path = "config/argus.json";
    std::string log_level;
    std::string log_file;
    bool viewer       = false;
    bool dump_config  = false;
    bool validate_only = false;
    int  stats_override = -1;

    // ---- Arguments ---------------------------------------------------------
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: " << arg << " needs " << what << "\n";
                std::exit(2);
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        }
        if (arg == "--version") {
            std::cout << "argus 0.1.0\n";
            return 0;
        }
        if (arg == "-c" || arg == "--config") {
            config_path = next("a path");
        } else if (arg == "-l" || arg == "--log-level") {
            log_level = next("a level");
        } else if (arg == "--log-file") {
            log_file = next("a path");
        } else if (arg == "-v" || arg == "--viewer") {
            viewer = true;
        } else if (arg == "--dump-config") {
            dump_config = true;
        } else if (arg == "--validate") {
            validate_only = true;
        } else if (arg == "--stats") {
            stats_override = std::atoi(next("a number").c_str());
        } else {
            std::cerr << "error: unknown option '" << arg << "'\n";
            print_usage();
            return 2;
        }
    }

    // ---- Configuration -----------------------------------------------------
    argus::Config cfg;
    try {
        cfg = argus::Config::load(config_path);
    } catch (const std::exception& e) {
        std::cerr << "\nerror loading configuration: " << e.what() << "\n\n";
        std::cerr << "If this is a fresh checkout, start from the example:\n";
        std::cerr << "    cp config/argus.example.json config/argus.json\n\n";
        return 1;
    }

    if (!log_level.empty()) {
        cfg.system.log_level = log_level;
    }
    if (!log_file.empty()) {
        cfg.system.log_file = log_file;
    }
    if (stats_override >= 0) {
        cfg.system.stats_interval_s = stats_override;
    }

    argus::log::set_level(argus::log::level_from_string(cfg.system.log_level));
    if (!cfg.system.log_file.empty()) {
        argus::log::set_log_file(cfg.system.log_file);
    }

    if (dump_config) {
        std::cout << cfg.to_json_string() << "\n";
        return 0;
    }

    // ---- Validation --------------------------------------------------------
    // Fail loudly at startup rather than behaving strangely at 3 a.m.
    const std::vector<std::string> problems = cfg.validate();
    if (!problems.empty()) {
        std::cerr << "\nconfiguration problems:\n";
        for (const auto& p : problems) {
            std::cerr << "  - " << p << "\n";
        }
        std::cerr << "\n";
        return 1;
    }

    if (validate_only) {
        std::cout << "configuration is valid (" << cfg.streams.size()
                  << " stream(s))\n";
        return 0;
    }

    // ---- Signals -----------------------------------------------------------
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // ---- Run ---------------------------------------------------------------
    try {
        argus::pipeline::Pipeline pipeline{std::move(cfg)};

        print_banner(pipeline.config(), pipeline);

        pipeline.start();

        if (viewer) {
            // OpenCV's GUI event loop must run on the thread that created the
            // windows, so the viewer owns the main thread. A small watchdog
            // relays Ctrl-C into the pipeline, since the viewer loop only
            // notices its own keypresses.
            std::atomic<bool> watchdog_done{false};
            std::thread watchdog{[&pipeline, &watchdog_done] {
                while (!watchdog_done.load(std::memory_order_relaxed)) {
                    if (g_stop_requested != 0) {
                        pipeline.request_stop();
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{150});
                }
            }};

            pipeline.run_viewer();

            watchdog_done.store(true, std::memory_order_relaxed);
            pipeline.request_stop();
            if (watchdog.joinable()) {
                watchdog.join();
            }
            pipeline.stop();
        } else {
            std::cout << "  running — press Ctrl-C to stop\n\n" << std::flush;
            while (g_stop_requested == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds{200});
            }
            std::cout << "\n  interrupt received, shutting down...\n" << std::flush;
            pipeline.stop();
        }
    } catch (const std::exception& e) {
        std::cerr << "\nfatal: " << e.what() << "\n\n";
        return 1;
    }

    return 0;
}
