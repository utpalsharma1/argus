// ---------------------------------------------------------------------------
// Telegram and webhook delivery, over libcurl.
//
// Telegram is a deliberate choice for a demonstrable system: it needs no
// server, no domain, no app store, and no infrastructure at all. Create a bot
// in two minutes, and alerts land on a phone. In a live demo the notification
// arriving on your phone mid-sentence is worth more than any slide.
//
// Everything in this file runs on the AlertBus delivery thread and is allowed
// to block. Nothing here is on the video path.
// ---------------------------------------------------------------------------
#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <vector>

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>

#include "argus/alert/alert_bus.hpp"
#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

namespace argus::alert {
namespace {

constexpr const char* kMod = "telegram";
constexpr long kTimeoutSeconds = 30;

/// libcurl hands us response bytes through this; we accumulate them so failures
/// can report what the server actually said instead of just a status code.
std::size_t write_callback(char* ptr, std::size_t size, std::size_t nmemb,
                           void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

/// One-time global libcurl initialisation. curl_global_init is not thread-safe
/// and must happen before any other curl call; a function-local static gives us
/// exactly-once semantics with no ordering worries.
void ensure_curl_initialised() {
    static const bool initialised = [] {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        return true;
    }();
    (void)initialised;
}

std::string severity_emoji(Severity s) {
    switch (s) {
        case Severity::Critical: return "\xF0\x9F\x94\xB4";  // red circle
        case Severity::High:     return "\xF0\x9F\x9F\xA0";  // orange circle
        case Severity::Medium:   return "\xF0\x9F\x9F\xA1";  // yellow circle
        default:                 return "\xF0\x9F\x94\xB5";  // blue circle
    }
}

/// Telegram's HTML parse mode requires these three characters escaped, or a
/// stray '<' in a detail string silently truncates the whole message.
std::string escape_html(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (const char c : in) {
        switch (c) {
            case '&': out += "&amp;";  break;
            case '<': out += "&lt;";   break;
            case '>': out += "&gt;";   break;
            default:  out += c;        break;
        }
    }
    return out;
}

std::string format_alert_text(const Alert& alert) {
    const std::time_t t = WallClock::to_time_t(alert.wall_time);
    std::tm tm_buf{};
#if defined(_WIN32)
    ::localtime_s(&tm_buf, &t);
#else
    ::localtime_r(&t, &tm_buf);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm_buf);

    std::ostringstream oss;
    oss << severity_emoji(alert.severity) << " <b>" << to_string(alert.severity)
        << "</b>  camera " << alert.stream_id << "\n";
    oss << "<i>" << stamp << "</i>   confidence " << std::fixed
        << std::setprecision(2) << alert.score << "\n\n";
    oss << escape_html(alert.summary) << "\n";

    if (!alert.evidence.empty()) {
        oss << "\n<b>Evidence</b>\n";
        std::size_t shown = 0;
        for (const auto& e : alert.evidence) {
            if (shown++ >= 5) {
                break;
            }
            oss << "\xE2\x80\xA2 " << escape_html(to_string(e.type)) << " ("
                << std::fixed << std::setprecision(2) << e.strength << ")";
            if (!e.detail.empty()) {
                oss << "\n  <code>" << escape_html(e.detail) << "</code>";
            }
            oss << "\n";
        }
    }

    return oss.str();
}

}  // namespace

// ---------------------------------------------------------------------------
// TelegramSink
// ---------------------------------------------------------------------------
TelegramSink::TelegramSink(std::string bot_token, std::string chat_id)
    : bot_token_{std::move(bot_token)}, chat_id_{std::move(chat_id)} {
    ensure_curl_initialised();
}

TelegramSink::~TelegramSink() = default;

bool TelegramSink::verify() const {
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return false;
    }

    const std::string url = "https://api.telegram.org/bot" + bot_token_ + "/getMe";
    std::string response;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);

    const CURLcode rc = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        LOG_ERROR(kMod, "getMe failed: " << curl_easy_strerror(rc));
        return false;
    }

    try {
        const auto j = nlohmann::json::parse(response);
        if (j.value("ok", false)) {
            const auto name = j["result"].value("username", std::string{"?"});
            LOG_INFO(kMod, "authenticated as @" << name);
            return true;
        }
        LOG_ERROR(kMod, "Telegram rejected the token: "
                            << j.value("description", std::string{"unknown"}));
    } catch (const std::exception& e) {
        LOG_ERROR(kMod, "cannot parse getMe response: " << e.what());
    }
    return false;
}

bool TelegramSink::send_message(const std::string& text) const {
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return false;
    }

    const std::string url =
        "https://api.telegram.org/bot" + bot_token_ + "/sendMessage";

    char* escaped_text = curl_easy_escape(curl, text.c_str(),
                                          static_cast<int>(text.size()));
    const std::string post = "chat_id=" + chat_id_ +
                             "&parse_mode=HTML&text=" +
                             (escaped_text != nullptr ? escaped_text : "");
    if (escaped_text != nullptr) {
        curl_free(escaped_text);
    }

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kTimeoutSeconds);

    const CURLcode rc = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        LOG_WARN(kMod, "sendMessage failed: " << curl_easy_strerror(rc));
        return false;
    }
    return true;
}

bool TelegramSink::send_photo(const std::string& caption,
                              const std::vector<std::uint8_t>& jpeg) const {
    if (jpeg.empty()) {
        return false;
    }

    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return false;
    }

    const std::string url =
        "https://api.telegram.org/bot" + bot_token_ + "/sendPhoto";

    curl_mime* mime = curl_mime_init(curl);

    curl_mimepart* part = curl_mime_addpart(mime);
    curl_mime_name(part, "chat_id");
    curl_mime_data(part, chat_id_.c_str(), CURL_ZERO_TERMINATED);

    part = curl_mime_addpart(mime);
    curl_mime_name(part, "parse_mode");
    curl_mime_data(part, "HTML", CURL_ZERO_TERMINATED);

    part = curl_mime_addpart(mime);
    curl_mime_name(part, "caption");
    curl_mime_data(part, caption.c_str(), CURL_ZERO_TERMINATED);

    // Send the JPEG straight from memory — writing it to a temp file first
    // would be two extra syscalls and a cleanup path for no benefit.
    part = curl_mime_addpart(mime);
    curl_mime_name(part, "photo");
    curl_mime_filename(part, "snapshot.jpg");
    curl_mime_type(part, "image/jpeg");
    curl_mime_data(part, reinterpret_cast<const char*>(jpeg.data()), jpeg.size());

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kTimeoutSeconds);

    const CURLcode rc = curl_easy_perform(curl);

    curl_mime_free(mime);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        LOG_WARN(kMod, "sendPhoto failed: " << curl_easy_strerror(rc));
        return false;
    }
    return true;
}

bool TelegramSink::send_video(const std::string& caption,
                              const std::string& path) const {
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return false;
    }

    const std::string url =
        "https://api.telegram.org/bot" + bot_token_ + "/sendVideo";

    curl_mime* mime = curl_mime_init(curl);

    curl_mimepart* part = curl_mime_addpart(mime);
    curl_mime_name(part, "chat_id");
    curl_mime_data(part, chat_id_.c_str(), CURL_ZERO_TERMINATED);

    part = curl_mime_addpart(mime);
    curl_mime_name(part, "caption");
    curl_mime_data(part, caption.c_str(), CURL_ZERO_TERMINATED);

    // supports_streaming lets the recipient start watching before the whole
    // file has transferred, which matters on a phone on mobile data.
    part = curl_mime_addpart(mime);
    curl_mime_name(part, "supports_streaming");
    curl_mime_data(part, "true", CURL_ZERO_TERMINATED);

    part = curl_mime_addpart(mime);
    curl_mime_name(part, "video");
    curl_mime_filedata(part, path.c_str());
    curl_mime_type(part, "video/mp4");

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    // Videos are the largest thing we send, so they get a longer budget.
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kTimeoutSeconds * 4);

    const CURLcode rc = curl_easy_perform(curl);

    curl_mime_free(mime);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        LOG_WARN(kMod, "sendVideo failed: " << curl_easy_strerror(rc));
        return false;
    }
    return true;
}

void TelegramSink::deliver(const Alert& alert) {
    metrics::ScopedTimer timer{metrics::histogram("alert.telegram")};

    // ---- Follow-up: the clip, and nothing else ----------------------------
    // The recipient already has the notification and the still. Repeating the
    // whole message would read as a second, separate incident.
    if (alert.kind == AlertKind::ClipFollowup) {
        if (alert.clip_path.empty()) {
            return;
        }
        const std::string caption =
            "Clip \xE2\x80\x94 camera " + std::to_string(alert.stream_id) +
            ", covering the seconds before AND after the trigger";

        if (send_video(caption, alert.clip_path)) {
            metrics::counter("alert.telegram_clip_sent").inc();
        } else {
            LOG_WARN(kMod, "clip upload failed for " << alert.clip_path);
        }
        return;
    }

    const std::string text = format_alert_text(alert);

    // Send the snapshot with the text as its caption, so the guard sees the
    // picture and the reason in one notification rather than two.
    bool sent = false;
    if (!alert.snapshot.empty()) {
        std::vector<std::uint8_t> jpeg;
        const std::vector<int> params{cv::IMWRITE_JPEG_QUALITY, 80};
        if (cv::imencode(".jpg", alert.snapshot, jpeg, params)) {
            sent = send_photo(text, jpeg);
        }
    }

    if (!sent) {
        sent = send_message(text);
    }

    // No clip is attached to an Initial alert by design — the footage after the
    // trigger has not happened yet. It arrives as a ClipFollowup, handled above.

    if (sent) {
        metrics::counter("alert.telegram_sent").inc();
    } else {
        metrics::counter("alert.telegram_failed").inc();
    }
}

// ---------------------------------------------------------------------------
// WebhookSink
// ---------------------------------------------------------------------------
WebhookSink::WebhookSink(std::string url) : url_{std::move(url)} {
    ensure_curl_initialised();
}

void WebhookSink::deliver(const Alert& alert) {
    metrics::ScopedTimer timer{metrics::histogram("alert.webhook")};

    nlohmann::json evidence = nlohmann::json::array();
    for (const auto& e : alert.evidence) {
        evidence.push_back({{"type", to_string(e.type)},
                            {"strength", e.strength},
                            {"subject", e.subject},
                            {"object", e.object},
                            {"detail", e.detail}});
    }

    const nlohmann::json payload{
        {"stream_id", alert.stream_id},
        {"severity", to_string(alert.severity)},
        {"score", alert.score},
        {"timestamp", std::chrono::duration_cast<std::chrono::seconds>(
                          alert.wall_time.time_since_epoch())
                          .count()},
        {"summary", alert.summary},
        {"clip_path", alert.clip_path},
        {"evidence", evidence}};

    const std::string body = payload.dump();

    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return;
    }

    curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url_.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kTimeoutSeconds);

    const CURLcode rc = curl_easy_perform(curl);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        LOG_WARN(kMod, "webhook POST failed: " << curl_easy_strerror(rc));
        metrics::counter("alert.webhook_failed").inc();
    } else {
        metrics::counter("alert.webhook_sent").inc();
    }
}

}  // namespace argus::alert
