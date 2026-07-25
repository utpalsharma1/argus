// ---------------------------------------------------------------------------
// argus/ingest/media_source.hpp
//
// Pulls video and audio off a camera (or a file) using FFmpeg's libav* C API.
//
// Plain English: this is the part that plugs into the camera. It speaks the
// network protocol IP cameras use (RTSP), pulls the compressed video off the
// wire, and turns it back into pictures. It also pulls the audio out of the
// same connection, because a camera's microphone rides along the same stream.
//
// WHY NOT OpenCV's VideoCapture, which is one line of code?
//
//   1. It gives you no audio at all. Half of Argus's senses, gone.
//   2. It hands you decoded pictures and throws the compressed data away. The
//      pre-roll buffer needs the *compressed* data — storing 10 seconds of
//      decoded 720p frames costs ~330 MB per camera; storing the compressed
//      bytes costs ~1 MB. That is a 300x difference and it decides whether
//      8 cameras fit in RAM.
//   3. No control over reconnection, timeouts, or transport. An RTSP camera on
//      a flaky WiFi link disconnects several times a day; VideoCapture just
//      returns false and leaves recovery to you, blind.
//
// So we use the layer underneath, which is what OpenCV itself calls.
// See docs/decisions/0003-libav-over-videocapture.md
// ---------------------------------------------------------------------------
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "argus/core/config.hpp"
#include "argus/core/types.hpp"

namespace argus::ingest {

// ---------------------------------------------------------------------------
// EncodedPacket
//
// One compressed chunk of video, exactly as it arrived from the camera. This is
// what goes into the pre-roll ring buffer.
//
// `keyframe` matters enormously: compressed video is a sequence of occasional
// complete pictures (keyframes) followed by many "difference from the previous
// picture" frames. You can only begin playback at a keyframe. Export a clip
// starting anywhere else and the player shows grey mush.
// ---------------------------------------------------------------------------
struct EncodedPacket {
    std::vector<std::uint8_t> data;
    std::int64_t pts{0};          ///< presentation timestamp, in stream time_base
    std::int64_t dts{0};          ///< decode timestamp
    std::int64_t duration{0};
    bool         keyframe{false};
    TimePoint    received_at{};
};

/// Everything ClipWriter needs to write these packets into an .mp4 without
/// re-encoding them. Copied out of libav so the writer never touches
/// MediaSource's internals.
struct CodecInfo {
    int          codec_id{0};       ///< AVCodecID as an int
    int          width{0};
    int          height{0};
    int          time_base_num{1};
    int          time_base_den{90000};
    double       fps{0.0};
    std::vector<std::uint8_t> extradata;  ///< SPS/PPS for H.264
    bool         valid{false};
};

// ---------------------------------------------------------------------------
// MediaSource
// ---------------------------------------------------------------------------
class MediaSource {
public:
    struct Callbacks {
        /// A decoded, downscaled, BGR frame ready for analysis. Called at most
        /// `target_fps` times per second.
        std::function<void(Frame&&)> on_video;

        /// Mono 16 kHz float audio. Called for every audio packet, since audio
        /// is cheap and we never want to miss a scream.
        std::function<void(AudioChunk&&)> on_audio;

        /// EVERY compressed video packet, undecoded. Feeds the pre-roll buffer.
        /// Called at the full stream rate, not the analysis rate.
        std::function<void(EncodedPacket&&)> on_packet;

        /// Connection established (or re-established), with codec details.
        std::function<void(const CodecInfo&)> on_connected;

        /// Fatal or transient error. MediaSource retries on its own; this is
        /// for logging and metrics.
        std::function<void(const std::string&)> on_error;
    };

    MediaSource(StreamConfig cfg, Callbacks callbacks);
    ~MediaSource();

    MediaSource(const MediaSource&)            = delete;
    MediaSource& operator=(const MediaSource&) = delete;
    MediaSource(MediaSource&&)                 = delete;
    MediaSource& operator=(MediaSource&&)      = delete;

    /// Spawn the reader thread. Returns immediately; connection happens
    /// asynchronously and failures are retried.
    void start();

    /// Signal the reader thread to stop and join it.
    void stop();

    [[nodiscard]] bool running() const noexcept {
        return running_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] bool connected() const noexcept {
        return connected_.load(std::memory_order_relaxed);
    }

    struct Stats {
        std::uint64_t packets_read{0};
        std::uint64_t frames_decoded{0};
        std::uint64_t frames_emitted{0};   ///< survived the fps throttle
        std::uint64_t frames_skipped{0};   ///< decoded but throttled away
        std::uint64_t audio_chunks{0};
        std::uint64_t decode_errors{0};
        std::uint64_t reconnects{0};
        double        measured_fps{0.0};
    };

    [[nodiscard]] Stats stats() const;

    [[nodiscard]] CodecInfo codec_info() const;

    [[nodiscard]] const StreamConfig& config() const noexcept { return cfg_; }

private:
    // The libav types are kept out of this header — including <libavformat/...>
    // everywhere would leak C macros (notably `PixelFormat`) into every
    // translation unit. All of it lives behind this pointer.
    struct Impl;

    void run();

    /// Open the URL and bring up decoders. False means "retry later".
    bool try_connect(bool network);
    bool setup_video();
    void setup_audio();

    /// Pump packets until the stream ends or errors. Returns when a reconnect
    /// is needed or a stop was requested.
    void read_loop(bool network);

    void handle_video_packet(bool network);
    void handle_audio_packet();

    /// Sleep for reconnect_delay_s, waking early if stop() is called.
    void interruptible_sleep(double seconds);

    StreamConfig             cfg_;
    Callbacks                cb_;
    std::unique_ptr<Impl>    impl_;
    std::thread              thread_;
    std::atomic<bool>        running_{false};
    std::atomic<bool>        connected_{false};
    std::atomic<bool>        stop_requested_{false};
};

}  // namespace argus::ingest
