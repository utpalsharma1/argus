// ---------------------------------------------------------------------------
// argus/core/log.hpp
//
// A small, dependency-free, thread-safe logger.
//
// Why not spdlog or fmt? Because every third-party library is one more thing
// that can fail to build on a fresh machine, and a logger is 120 lines. The
// dependency budget is better spent on ONNX Runtime and FFmpeg, which we
// genuinely cannot write ourselves. See docs/decisions/0004-dependency-budget.md
//
// Usage:
//     LOG_INFO("ingest", "opened " << url << " at " << w << "x" << h);
//     LOG_WARN("vision", "dropped " << n << " frames");
//
// The stream syntax means arguments are only formatted if the level is enabled,
// so LOG_TRACE in a hot loop costs one integer comparison when tracing is off.
// ---------------------------------------------------------------------------
#pragma once

#include <sstream>
#include <string>
#include <string_view>

namespace argus::log {

enum class Level : int {
    Trace = 0,
    Debug,
    Info,
    Warn,
    Error,
    Off,
};

/// Messages below this level are discarded. Default: Info.
void set_level(Level lvl) noexcept;

[[nodiscard]] Level current_level() noexcept;

[[nodiscard]] bool enabled(Level lvl) noexcept;

/// Parse "trace"/"debug"/"info"/"warn"/"error"/"off" (case-insensitive).
/// Returns Info for anything unrecognised.
[[nodiscard]] Level level_from_string(std::string_view s) noexcept;

/// Mirror all output to a file in addition to the console. Empty string
/// disables file logging.
void set_log_file(const std::string& path);

/// Emit one already-formatted line. Thread-safe: lines from different threads
/// never interleave.
void write(Level lvl, std::string_view module, std::string_view message) noexcept;

}  // namespace argus::log

// ---------------------------------------------------------------------------
// Macros
//
// The do/while(0) wrapper makes the macro behave like a single statement, so
// `if (x) LOG_INFO(...); else ...` compiles correctly.
// ---------------------------------------------------------------------------
#define ARGUS_LOG_AT(level, module, expr)                                      \
    do {                                                                       \
        if (::argus::log::enabled(level)) {                                    \
            std::ostringstream _argus_oss;                                     \
            _argus_oss << expr;                                                \
            ::argus::log::write((level), (module), _argus_oss.str());          \
        }                                                                      \
    } while (false)

#define LOG_TRACE(module, expr) ARGUS_LOG_AT(::argus::log::Level::Trace, module, expr)
#define LOG_DEBUG(module, expr) ARGUS_LOG_AT(::argus::log::Level::Debug, module, expr)
#define LOG_INFO(module, expr)  ARGUS_LOG_AT(::argus::log::Level::Info,  module, expr)
#define LOG_WARN(module, expr)  ARGUS_LOG_AT(::argus::log::Level::Warn,  module, expr)
#define LOG_ERROR(module, expr) ARGUS_LOG_AT(::argus::log::Level::Error, module, expr)
