#include "argus/core/log.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>

#if !defined(_WIN32)
#  include <unistd.h>  // isatty
#endif

namespace argus::log {
namespace {

std::atomic<Level> g_level{Level::Info};

// One mutex guards both the console and the file so a single log line is
// written atomically to both. Without it, two threads logging simultaneously
// produce interleaved garbage.
std::mutex    g_mutex;
std::ofstream g_file;

/// ANSI colour codes. Disabled automatically when stderr is not a terminal
/// (e.g. redirected to a file or piped), so log files stay clean.
bool colour_enabled() {
    static const bool enabled = [] {
#if defined(_WIN32)
        return false;
#else
        return ::isatty(2) != 0;
#endif
    }();
    return enabled;
}

const char* level_name(Level lvl) noexcept {
    switch (lvl) {
        case Level::Trace: return "TRACE";
        case Level::Debug: return "DEBUG";
        case Level::Info:  return "INFO ";
        case Level::Warn:  return "WARN ";
        case Level::Error: return "ERROR";
        case Level::Off:   return "OFF  ";
    }
    return "?????";
}

const char* level_colour(Level lvl) noexcept {
    if (!colour_enabled()) {
        return "";
    }
    switch (lvl) {
        case Level::Trace: return "\033[0;90m";  // grey
        case Level::Debug: return "\033[0;36m";  // cyan
        case Level::Info:  return "\033[0;32m";  // green
        case Level::Warn:  return "\033[0;33m";  // yellow
        case Level::Error: return "\033[0;31m";  // red
        case Level::Off:   return "";
    }
    return "";
}

const char* colour_reset() noexcept { return colour_enabled() ? "\033[0m" : ""; }

/// "14:22:07.431" — time of day with milliseconds. Date is omitted because
/// these logs are read live; the file name carries the date.
std::string timestamp() {
    using namespace std::chrono;
    const auto now  = system_clock::now();
    const auto secs = time_point_cast<seconds>(now);
    const auto ms   = duration_cast<milliseconds>(now - secs).count();

    const std::time_t t = system_clock::to_time_t(now);
    std::tm tm_buf{};
#if defined(_WIN32)
    ::localtime_s(&tm_buf, &t);
#else
    ::localtime_r(&t, &tm_buf);
#endif

    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm_buf);

    std::ostringstream oss;
    oss << buf << '.' << std::setw(3) << std::setfill('0') << ms;
    return oss.str();
}

}  // namespace

void set_level(Level lvl) noexcept { g_level.store(lvl, std::memory_order_relaxed); }

Level current_level() noexcept { return g_level.load(std::memory_order_relaxed); }

bool enabled(Level lvl) noexcept {
    return static_cast<int>(lvl) >= static_cast<int>(current_level());
}

Level level_from_string(std::string_view s) noexcept {
    auto eq = [s](std::string_view other) {
        if (s.size() != other.size()) {
            return false;
        }
        for (std::size_t i = 0; i < s.size(); ++i) {
            const char a = (s[i] >= 'A' && s[i] <= 'Z')
                               ? static_cast<char>(s[i] - 'A' + 'a')
                               : s[i];
            if (a != other[i]) {
                return false;
            }
        }
        return true;
    };

    if (eq("trace")) return Level::Trace;
    if (eq("debug")) return Level::Debug;
    if (eq("info"))  return Level::Info;
    if (eq("warn"))  return Level::Warn;
    if (eq("error")) return Level::Error;
    if (eq("off"))   return Level::Off;
    return Level::Info;
}

void set_log_file(const std::string& path) {
    const std::lock_guard lock{g_mutex};
    if (g_file.is_open()) {
        g_file.close();
    }
    if (!path.empty()) {
        g_file.open(path, std::ios::app);
    }
}

void write(Level lvl, std::string_view module, std::string_view message) noexcept {
    try {
        const std::string ts = timestamp();

        const std::lock_guard lock{g_mutex};

        std::cerr << level_colour(lvl) << ts << ' ' << level_name(lvl)
                  << colour_reset() << " [" << module << "] " << message << '\n';

        if (g_file.is_open()) {
            g_file << ts << ' ' << level_name(lvl) << " [" << module << "] "
                   << message << '\n';
            g_file.flush();
        }
    } catch (...) {
        // A logger must never take the process down. If formatting or I/O
        // throws, we silently drop the line rather than propagate.
    }
}

}  // namespace argus::log
