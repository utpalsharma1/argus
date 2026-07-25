// ---------------------------------------------------------------------------
// argus/alert/alert_bus.hpp
//
// Delivering alerts without ever stalling the pipeline.
//
// THE PROBLEM, in plain English: sending a video clip over the internet takes
// one to five seconds. If that upload happens on the thread that is processing
// video, every camera freezes for those seconds — exactly at the moment
// something is happening, which is the worst possible time to go blind.
//
// It is worse than it sounds, because the failure is invisible in testing. On a
// developer's fast connection the upload takes 200 ms and nobody notices. At a
// site with a congested uplink it takes eight seconds, and the system drops
// two hundred frames of the incident it was built to capture.
//
// THE FIX: a producer-consumer queue. The pipeline drops an alert into the
// queue and immediately carries on — a memory write, a few microseconds. A
// separate delivery thread picks it up and does the slow work. Nothing that
// touches the network is ever on the path of anything that touches video.
//
// Technical name: asynchronous producer-consumer with a dedicated worker.
//
// Note the queue's overflow policy here is Block, not DropOldest — the opposite
// of the video path. Video frames are replaceable; alerts are not. If the
// delivery thread has fallen far enough behind to fill the queue, something is
// badly wrong and we would rather apply backpressure than silently discard an
// alarm.
// ---------------------------------------------------------------------------
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "argus/core/bounded_queue.hpp"
#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::alert {

/// One destination an alert can be delivered to.
class AlertSink {
public:
    virtual ~AlertSink() = default;

    /// Deliver the alert. Called on the delivery thread and allowed to block.
    /// Must not throw — the bus catches, but a sink that throws per alert is a
    /// bug worth finding.
    virtual void deliver(const Alert& alert) = 0;

    [[nodiscard]] virtual std::string name() const = 0;
};

/// Prints to the console. Always enabled — a system whose only alert channel is
/// an external service is a system that is silently dead when that service is.
class ConsoleSink final : public AlertSink {
public:
    void deliver(const Alert& alert) override;
    [[nodiscard]] std::string name() const override { return "console"; }
};

/// Sends a message, snapshot and clip to a Telegram chat.
class TelegramSink final : public AlertSink {
public:
    TelegramSink(std::string bot_token, std::string chat_id);
    ~TelegramSink() override;

    void deliver(const Alert& alert) override;
    [[nodiscard]] std::string name() const override { return "telegram"; }

    /// Verify the credentials at startup rather than discovering they are wrong
    /// during the first real incident.
    [[nodiscard]] bool verify() const;

private:
    [[nodiscard]] bool send_message(const std::string& text) const;
    [[nodiscard]] bool send_photo(const std::string& caption,
                                  const std::vector<std::uint8_t>& jpeg) const;
    [[nodiscard]] bool send_video(const std::string& caption,
                                  const std::string& path) const;

    std::string bot_token_;
    std::string chat_id_;
};

/// POSTs the alert as JSON to an arbitrary URL, so Argus can drive whatever
/// system a site already runs.
class WebhookSink final : public AlertSink {
public:
    explicit WebhookSink(std::string url);
    void deliver(const Alert& alert) override;
    [[nodiscard]] std::string name() const override { return "webhook"; }

private:
    std::string url_;
};

// ---------------------------------------------------------------------------
// AlertBus
// ---------------------------------------------------------------------------
class AlertBus {
public:
    explicit AlertBus(AlertConfig cfg);
    ~AlertBus();

    AlertBus(const AlertBus&)            = delete;
    AlertBus& operator=(const AlertBus&) = delete;

    void add_sink(std::unique_ptr<AlertSink> sink);

    /// Start the delivery thread.
    void start();

    /// Stop accepting alerts, deliver whatever is queued, then join.
    ///
    /// Draining rather than dropping matters: an alert raised in the final
    /// second before shutdown is exactly the one you want delivered.
    void stop();

    /// Queue an alert. Returns immediately. Safe to call from any thread.
    void publish(Alert alert);

    [[nodiscard]] std::size_t pending() const { return queue_.size(); }
    [[nodiscard]] std::uint64_t delivered() const noexcept {
        return delivered_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t failed() const noexcept {
        return failed_.load(std::memory_order_relaxed);
    }

    /// Build the sinks the config asks for. Separated so tests can construct a
    /// bus with only a recording sink.
    void configure_sinks_from_config();

private:
    void run();

    AlertConfig                             cfg_;
    std::vector<std::unique_ptr<AlertSink>> sinks_;
    BoundedQueue<Alert>                     queue_;
    std::thread                             thread_;
    std::atomic<bool>                       running_{false};
    std::atomic<std::uint64_t>              delivered_{0};
    std::atomic<std::uint64_t>              failed_{0};
};

}  // namespace argus::alert
