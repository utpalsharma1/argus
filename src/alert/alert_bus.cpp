#include "argus/alert/alert_bus.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

namespace argus::alert {
namespace {
constexpr const char* kMod = "alert";
}

// ---------------------------------------------------------------------------
// ConsoleSink
// ---------------------------------------------------------------------------
void ConsoleSink::deliver(const Alert& alert) {
    // The follow-up carries only the clip. Reprinting the whole banner would
    // read as a second, separate incident.
    if (alert.kind == AlertKind::ClipFollowup) {
        std::cout << "   clip ready (camera " << alert.stream_id << "): "
                  << alert.clip_path << "\n" << std::flush;
        return;
    }

    const std::time_t t = WallClock::to_time_t(alert.wall_time);
    std::tm tm_buf{};
#if defined(_WIN32)
    ::localtime_s(&tm_buf, &t);
#else
    ::localtime_r(&t, &tm_buf);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm_buf);

    std::ostringstream oss;
    oss << "\n";
    oss << "  ==========================================================\n";
    oss << "   " << to_string(alert.severity) << " ALERT   camera " << alert.stream_id
        << "   score " << std::fixed << std::setprecision(2) << alert.score << "\n";
    oss << "   " << stamp << "\n";
    oss << "  ----------------------------------------------------------\n";
    oss << "   " << alert.summary << "\n";

    if (!alert.evidence.empty()) {
        oss << "\n   Evidence:\n";
        for (const auto& e : alert.evidence) {
            oss << "     - " << std::left << std::setw(18) << to_string(e.type)
                << " " << std::fixed << std::setprecision(2) << e.strength;
            if (e.subject != kInvalidTrack) {
                oss << "  track " << e.subject;
                if (e.object != kInvalidTrack) {
                    oss << " -> " << e.object;
                }
            }
            if (!e.detail.empty()) {
                oss << "\n       " << e.detail;
            }
            oss << "\n";
        }
    }

    if (!alert.clip_path.empty()) {
        oss << "\n   Clip: " << alert.clip_path << "\n";
    }
    oss << "  ==========================================================\n";

    std::cout << oss.str() << std::flush;
}

// ---------------------------------------------------------------------------
// AlertBus
// ---------------------------------------------------------------------------
AlertBus::AlertBus(AlertConfig cfg)
    : cfg_{std::move(cfg)},
      // Block rather than drop: alerts are not replaceable the way frames are.
      queue_{64, OverflowPolicy::Block} {}

AlertBus::~AlertBus() { stop(); }

void AlertBus::add_sink(std::unique_ptr<AlertSink> sink) {
    if (sink) {
        LOG_INFO(kMod, "sink registered: " << sink->name());
        sinks_.push_back(std::move(sink));
    }
}

void AlertBus::configure_sinks_from_config() {
    if (cfg_.console_enabled) {
        add_sink(std::make_unique<ConsoleSink>());
    }

    if (cfg_.telegram_enabled && !cfg_.telegram_bot_token.empty() &&
        !cfg_.telegram_chat_id.empty()) {
        auto tg = std::make_unique<TelegramSink>(cfg_.telegram_bot_token,
                                                 cfg_.telegram_chat_id);
        // Fail loudly at startup rather than during the first real incident.
        if (tg->verify()) {
            add_sink(std::move(tg));
        } else {
            LOG_ERROR(kMod, "Telegram credentials rejected — alerts will NOT be "
                            "sent to Telegram. Check ARGUS_TELEGRAM_TOKEN and "
                            "ARGUS_TELEGRAM_CHAT_ID.");
        }
    }

    if (!cfg_.webhook_url.empty()) {
        add_sink(std::make_unique<WebhookSink>(cfg_.webhook_url));
    }
}

void AlertBus::start() {
    if (running_.exchange(true)) {
        return;
    }
    thread_ = std::thread{[this] { run(); }};
    LOG_INFO(kMod, "delivery thread started with " << sinks_.size() << " sink(s)");
}

void AlertBus::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    queue_.close();
    if (thread_.joinable()) {
        thread_.join();
    }
    LOG_INFO(kMod, "delivery thread stopped (" << delivered_.load()
                                               << " delivered, " << failed_.load()
                                               << " failed)");
}

void AlertBus::publish(Alert alert) {
    // Filter here rather than at the call site so the severity policy lives in
    // one place.
    if (static_cast<int>(alert.severity) < static_cast<int>(cfg_.min_severity)) {
        metrics::counter("alert.suppressed_by_severity").inc();
        return;
    }

    if (!queue_.push(std::move(alert))) {
        metrics::counter("alert.publish_failed").inc();
        LOG_WARN(kMod, "alert dropped — bus is closed or full");
    }
}

void AlertBus::run() {
    while (true) {
        auto alert = queue_.pop();
        if (!alert) {
            break;  // closed and drained
        }

        metrics::ScopedTimer timer{metrics::histogram("alert.deliver")};

        for (auto& sink : sinks_) {
            try {
                sink->deliver(*alert);
                delivered_.fetch_add(1, std::memory_order_relaxed);
            } catch (const std::exception& e) {
                failed_.fetch_add(1, std::memory_order_relaxed);
                LOG_ERROR(kMod, "sink '" << sink->name()
                                         << "' threw: " << e.what());
            } catch (...) {
                failed_.fetch_add(1, std::memory_order_relaxed);
                LOG_ERROR(kMod, "sink '" << sink->name() << "' threw unknown");
            }
        }
    }
}

}  // namespace argus::alert
