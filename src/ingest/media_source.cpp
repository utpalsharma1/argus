#include "argus/ingest/media_source.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>

#include <opencv2/imgproc.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#if defined(__linux__)
#  include <pthread.h>
#endif

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

// FFmpeg 5.1 (libavutil 57.24.100) replaced the integer channel-layout bitmask
// with the AVChannelLayout struct. Ubuntu 22.04 ships FFmpeg 4.4 (old API),
// 24.04 ships 6.1 (new API). Supporting both is three #ifdefs and means the
// project builds on either without the user having to care.
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 24, 100)
#  define ARGUS_FFMPEG_NEW_CHLAYOUT 1
#else
#  define ARGUS_FFMPEG_NEW_CHLAYOUT 0
#endif

namespace argus::ingest {
namespace {

constexpr const char* kMod        = "ingest";
constexpr int         kAudioRate  = 16000;
constexpr int         kOpenTimeoutS = 10;
constexpr int         kReadTimeoutS = 8;

std::string av_err(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buf, sizeof(buf));
    return std::string{buf} + " (" + std::to_string(code) + ")";
}

bool is_network_url(const std::string& url) {
    static constexpr const char* kSchemes[] = {
        "rtsp://", "rtmp://", "http://", "https://", "udp://", "tcp://", "srt://"};
    for (const char* s : kSchemes) {
        if (url.rfind(s, 0) == 0) {
            return true;
        }
    }
    return false;
}

struct InterruptContext {
    std::atomic<bool>* stop_requested{nullptr};
    TimePoint          deadline{};
};

/// libav calls this repeatedly while blocked in a network read. Returning
/// non-zero aborts the operation.
///
/// Without it, a camera that stops responding mid-read leaves this thread
/// blocked in recv() forever. The process stays alive, the stream is dead, and
/// nothing ever reconnects — the single most common failure mode of naive RTSP
/// clients, and invisible in testing because it needs a real flaky network to
/// reproduce.
int interrupt_callback(void* opaque) {
    auto* ctx = static_cast<InterruptContext*>(opaque);
    if (ctx == nullptr) {
        return 0;
    }
    if (ctx->stop_requested != nullptr &&
        ctx->stop_requested->load(std::memory_order_relaxed)) {
        return 1;
    }
    return Clock::now() > ctx->deadline ? 1 : 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// Impl — all libav state, kept out of the public header.
// ---------------------------------------------------------------------------
struct MediaSource::Impl {
    AVFormatContext* fmt{nullptr};
    AVCodecContext*  vdec{nullptr};
    AVCodecContext*  adec{nullptr};
    SwsContext*      sws{nullptr};
    SwrContext*      swr{nullptr};

    AVPacket* pkt{nullptr};
    AVFrame*  vframe{nullptr};
    AVFrame*  aframe{nullptr};

    int video_index{-1};
    int audio_index{-1};

    int     out_width{0};
    int     out_height{0};
    cv::Mat bgr;                         ///< reused; avoids a malloc per frame
    std::vector<std::uint8_t> audio_buf;

    InterruptContext interrupt{};
    CodecInfo        codec_info{};

    TimePoint    last_emit{};
    TimePoint    first_frame_wall{};
    std::int64_t first_frame_pts{AV_NOPTS_VALUE};

    mutable std::mutex mutex;
    Stats              stats{};

    ~Impl() { close(); }

    void close() {
        if (sws != nullptr) {
            sws_freeContext(sws);
            sws = nullptr;
        }
        if (swr != nullptr) {
            swr_free(&swr);
        }
        if (vdec != nullptr) {
            avcodec_free_context(&vdec);
        }
        if (adec != nullptr) {
            avcodec_free_context(&adec);
        }
        if (fmt != nullptr) {
            avformat_close_input(&fmt);
        }
        if (pkt != nullptr) {
            av_packet_free(&pkt);
        }
        if (vframe != nullptr) {
            av_frame_free(&vframe);
        }
        if (aframe != nullptr) {
            av_frame_free(&aframe);
        }
        video_index = -1;
        audio_index = -1;
    }
};

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
MediaSource::MediaSource(StreamConfig cfg, Callbacks callbacks)
    : cfg_{std::move(cfg)},
      cb_{std::move(callbacks)},
      impl_{std::make_unique<Impl>()} {
    // libav is extremely chatty at its default level and would drown our own
    // logs. Errors still reach us through return codes.
    av_log_set_level(AV_LOG_ERROR);
    avformat_network_init();
}

MediaSource::~MediaSource() { stop(); }

void MediaSource::start() {
    if (running_.exchange(true)) {
        return;
    }
    stop_requested_.store(false, std::memory_order_relaxed);
    thread_ = std::thread{[this] { run(); }};

#if defined(__linux__)
    const std::string name = ("argus-in-" + std::to_string(cfg_.id)).substr(0, 15);
    ::pthread_setname_np(thread_.native_handle(), name.c_str());
#endif
}

void MediaSource::stop() {
    if (!running_.load(std::memory_order_relaxed)) {
        return;
    }
    stop_requested_.store(true, std::memory_order_relaxed);
    if (thread_.joinable()) {
        thread_.join();
    }
    running_.store(false, std::memory_order_relaxed);
    connected_.store(false, std::memory_order_relaxed);
}

MediaSource::Stats MediaSource::stats() const {
    const std::lock_guard lock{impl_->mutex};
    return impl_->stats;
}

CodecInfo MediaSource::codec_info() const {
    const std::lock_guard lock{impl_->mutex};
    return impl_->codec_info;
}

void MediaSource::interruptible_sleep(double seconds) {
    const auto until = Clock::now() +
                       std::chrono::duration_cast<Clock::duration>(
                           std::chrono::duration<double>{seconds});
    while (Clock::now() < until && !stop_requested_.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
    }
}

// ---------------------------------------------------------------------------
// The reader thread
// ---------------------------------------------------------------------------
void MediaSource::run() {
    const bool network = is_network_url(cfg_.url);

    while (!stop_requested_.load(std::memory_order_relaxed)) {
        impl_->close();
        connected_.store(false, std::memory_order_relaxed);

        if (try_connect(network)) {
            connected_.store(true, std::memory_order_relaxed);
            if (cb_.on_connected) {
                cb_.on_connected(codec_info());
            }
            read_loop(network);
        }

        connected_.store(false, std::memory_order_relaxed);
        impl_->close();

        if (stop_requested_.load(std::memory_order_relaxed)) {
            break;
        }

        {
            const std::lock_guard lock{impl_->mutex};
            ++impl_->stats.reconnects;
        }
        metrics::counter("ingest.reconnects").inc();

        LOG_INFO(kMod, "[" << cfg_.name << "] retrying in "
                           << cfg_.reconnect_delay_s << "s");
        interruptible_sleep(cfg_.reconnect_delay_s);
    }

    impl_->close();
    LOG_INFO(kMod, "[" << cfg_.name << "] reader thread exiting");
}

// ---------------------------------------------------------------------------
// Connect
// ---------------------------------------------------------------------------
bool MediaSource::try_connect(bool network) {
    auto& m = *impl_;

    AVDictionary* opts = nullptr;
    if (network) {
        // TCP rather than UDP. UDP has lower latency in theory; in practice on
        // WiFi it drops packets, which corrupts the compressed stream and
        // produces green smears that the detector then confidently analyses.
        // Correctness beats a few milliseconds.
        av_dict_set(&opts, "rtsp_transport", "tcp", 0);

        // Socket timeout in microseconds. The option was renamed from
        // "stimeout" to "timeout" in FFmpeg 5.0; setting both is harmless
        // because libav ignores keys it does not know.
        av_dict_set(&opts, "stimeout", "5000000", 0);
        av_dict_set(&opts, "timeout",  "5000000", 0);

        av_dict_set(&opts, "max_delay",   "500000", 0);
        av_dict_set(&opts, "buffer_size", "1048576", 0);

        // Do not let libav accumulate an internal buffer. A media player wants
        // smooth playback and buffers happily; we want the freshest possible
        // frame and would rather see a stutter than analyse the past.
        av_dict_set(&opts, "fflags", "nobuffer", 0);
        av_dict_set(&opts, "flags",  "low_delay", 0);
    }

    m.fmt = avformat_alloc_context();
    if (m.fmt == nullptr) {
        av_dict_free(&opts);
        if (cb_.on_error) {
            cb_.on_error("out of memory allocating AVFormatContext");
        }
        return false;
    }

    m.interrupt.stop_requested         = &stop_requested_;
    m.interrupt.deadline               = Clock::now() + std::chrono::seconds{kOpenTimeoutS};
    m.fmt->interrupt_callback.callback = interrupt_callback;
    m.fmt->interrupt_callback.opaque   = &m.interrupt;

    LOG_INFO(kMod, "[" << cfg_.name << "] connecting to " << cfg_.url);

    int rc = avformat_open_input(&m.fmt, cfg_.url.c_str(), nullptr, &opts);
    av_dict_free(&opts);

    if (rc < 0) {
        const std::string msg = "open failed: " + av_err(rc);
        LOG_WARN(kMod, "[" << cfg_.name << "] " << msg);
        if (cb_.on_error) {
            cb_.on_error(msg);
        }
        metrics::counter("ingest.connect_failures").inc();
        return false;
    }

    m.interrupt.deadline = Clock::now() + std::chrono::seconds{kOpenTimeoutS};
    rc = avformat_find_stream_info(m.fmt, nullptr);
    if (rc < 0) {
        LOG_WARN(kMod, "[" << cfg_.name << "] stream info failed: " << av_err(rc));
        return false;
    }

    m.video_index = av_find_best_stream(m.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (m.video_index < 0) {
        LOG_ERROR(kMod, "[" << cfg_.name << "] no video stream found");
        if (cb_.on_error) {
            cb_.on_error("no video stream");
        }
        return false;
    }

    if (!setup_video()) {
        return false;
    }

    if (cfg_.audio_enabled) {
        m.audio_index = av_find_best_stream(m.fmt, AVMEDIA_TYPE_AUDIO, -1, -1,
                                            nullptr, 0);
        if (m.audio_index >= 0) {
            setup_audio();
        } else {
            LOG_INFO(kMod, "[" << cfg_.name << "] no audio track — video only");
        }
    }

    m.pkt    = av_packet_alloc();
    m.vframe = av_frame_alloc();
    m.aframe = av_frame_alloc();

    if (m.pkt == nullptr || m.vframe == nullptr || m.aframe == nullptr) {
        LOG_ERROR(kMod, "[" << cfg_.name << "] packet/frame allocation failed");
        return false;
    }

    // Pretend the last emission was a second ago so the first frame is never
    // throttled away.
    m.last_emit        = Clock::now() - std::chrono::seconds{1};
    m.first_frame_wall = TimePoint{};
    m.first_frame_pts  = AV_NOPTS_VALUE;

    return true;
}

bool MediaSource::setup_video() {
    auto& m = *impl_;

    AVStream*      vs  = m.fmt->streams[m.video_index];
    const AVCodec* dec = avcodec_find_decoder(vs->codecpar->codec_id);
    if (dec == nullptr) {
        LOG_ERROR(kMod, "[" << cfg_.name << "] no decoder available for this codec");
        return false;
    }

    m.vdec = avcodec_alloc_context3(dec);
    if (m.vdec == nullptr) {
        return false;
    }
    avcodec_parameters_to_context(m.vdec, vs->codecpar);

    // Slice threading inside the decoder. Costs a little latency because it
    // pipelines, but nearly halves decode time on multi-core — and at eight
    // streams decode, not inference, is the dominant cost.
    m.vdec->thread_count = 2;
    m.vdec->thread_type  = FF_THREAD_SLICE;

    const int rc = avcodec_open2(m.vdec, dec, nullptr);
    if (rc < 0) {
        LOG_ERROR(kMod, "[" << cfg_.name << "] decoder open failed: " << av_err(rc));
        return false;
    }

    const int src_w = m.vdec->width;
    const int src_h = m.vdec->height;
    if (src_w <= 0 || src_h <= 0) {
        LOG_ERROR(kMod, "[" << cfg_.name << "] invalid video dimensions");
        return false;
    }

    if (cfg_.analysis_width > 0 && cfg_.analysis_width < src_w) {
        m.out_width = cfg_.analysis_width;
        // Preserve aspect ratio, force an even height — some swscale SIMD paths
        // require it and silently fall back to the slow path otherwise.
        m.out_height = ((src_h * cfg_.analysis_width / src_w) + 1) & ~1;
    } else {
        m.out_width  = src_w;
        m.out_height = src_h;
    }

    // One call that both colour-converts (YUV -> BGR) and rescales. Doing them
    // as two passes would cost an extra full traversal of the frame in memory,
    // which at 720p is ~1.4 MB of pure memory bandwidth per frame.
    m.sws = sws_getContext(src_w, src_h, m.vdec->pix_fmt,
                           m.out_width, m.out_height, AV_PIX_FMT_BGR24,
                           SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (m.sws == nullptr) {
        LOG_ERROR(kMod, "[" << cfg_.name << "] failed to create scaler context");
        return false;
    }

    m.bgr.create(m.out_height, m.out_width, CV_8UC3);

    {
        const std::lock_guard lock{m.mutex};
        m.codec_info.codec_id      = static_cast<int>(vs->codecpar->codec_id);
        m.codec_info.width         = src_w;
        m.codec_info.height        = src_h;
        m.codec_info.time_base_num = vs->time_base.num;
        m.codec_info.time_base_den = vs->time_base.den;
        m.codec_info.fps = (vs->avg_frame_rate.den > 0) ? av_q2d(vs->avg_frame_rate) : 0.0;
        if (vs->codecpar->extradata != nullptr && vs->codecpar->extradata_size > 0) {
            m.codec_info.extradata.assign(
                vs->codecpar->extradata,
                vs->codecpar->extradata + vs->codecpar->extradata_size);
        }
        m.codec_info.valid = true;
    }

    LOG_INFO(kMod, "[" << cfg_.name << "] connected: " << src_w << "x" << src_h
                       << " -> " << m.out_width << "x" << m.out_height
                       << ", source " << m.codec_info.fps << " fps, analysing at "
                       << cfg_.target_fps << " fps");
    return true;
}

void MediaSource::setup_audio() {
    auto& m = *impl_;

    AVStream*      as  = m.fmt->streams[m.audio_index];
    const AVCodec* dec = avcodec_find_decoder(as->codecpar->codec_id);
    if (dec == nullptr) {
        m.audio_index = -1;
        return;
    }

    m.adec = avcodec_alloc_context3(dec);
    if (m.adec == nullptr) {
        m.audio_index = -1;
        return;
    }
    avcodec_parameters_to_context(m.adec, as->codecpar);

    if (avcodec_open2(m.adec, dec, nullptr) < 0) {
        LOG_WARN(kMod, "[" << cfg_.name << "] audio decoder failed — audio disabled");
        avcodec_free_context(&m.adec);
        m.audio_index = -1;
        return;
    }

    // Normalise whatever the camera sends — any sample rate, any channel
    // layout, any sample format — into the one format the analyser understands:
    // 16 kHz mono 32-bit float. Doing this once here means every downstream
    // stage can assume a single format.
#if ARGUS_FFMPEG_NEW_CHLAYOUT
    AVChannelLayout out_layout;
    av_channel_layout_default(&out_layout, 1);
    const int rc = swr_alloc_set_opts2(&m.swr,
                                       &out_layout, AV_SAMPLE_FMT_FLT, kAudioRate,
                                       &m.adec->ch_layout, m.adec->sample_fmt,
                                       m.adec->sample_rate,
                                       0, nullptr);
    av_channel_layout_uninit(&out_layout);
    if (rc < 0) {
        m.swr = nullptr;
    }
#else
    std::int64_t in_layout = static_cast<std::int64_t>(m.adec->channel_layout);
    if (in_layout == 0) {
        in_layout = av_get_default_channel_layout(m.adec->channels);
    }
    m.swr = swr_alloc_set_opts(nullptr,
                               AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_FLT, kAudioRate,
                               in_layout, m.adec->sample_fmt, m.adec->sample_rate,
                               0, nullptr);
#endif

    if (m.swr == nullptr || swr_init(m.swr) < 0) {
        LOG_WARN(kMod, "[" << cfg_.name << "] resampler init failed — audio disabled");
        if (m.swr != nullptr) {
            swr_free(&m.swr);
        }
        avcodec_free_context(&m.adec);
        m.audio_index = -1;
        return;
    }

    LOG_INFO(kMod, "[" << cfg_.name << "] audio: " << m.adec->sample_rate
                       << " Hz -> " << kAudioRate << " Hz mono");
}

// ---------------------------------------------------------------------------
// Read loop
// ---------------------------------------------------------------------------
void MediaSource::read_loop(bool network) {
    auto& m = *impl_;

    while (!stop_requested_.load(std::memory_order_relaxed)) {
        m.interrupt.deadline = Clock::now() + std::chrono::seconds{kReadTimeoutS};

        const int rc = av_read_frame(m.fmt, m.pkt);

        if (rc == AVERROR_EOF) {
            if (network) {
                LOG_WARN(kMod, "[" << cfg_.name << "] stream ended — reconnecting");
                return;
            }
            // A local file ran out. Loop it: both development and benchmarking
            // want an endless stream from a fixed recording.
            LOG_INFO(kMod, "[" << cfg_.name << "] file ended — looping");
            av_seek_frame(m.fmt, m.video_index, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(m.vdec);
            if (m.adec != nullptr) {
                avcodec_flush_buffers(m.adec);
            }
            m.first_frame_wall = TimePoint{};
            m.first_frame_pts  = AV_NOPTS_VALUE;
            continue;
        }

        if (rc < 0) {
            if (!stop_requested_.load(std::memory_order_relaxed)) {
                LOG_WARN(kMod, "[" << cfg_.name << "] read error: " << av_err(rc));
                metrics::counter("ingest.read_errors").inc();
            }
            return;
        }

        {
            const std::lock_guard lock{m.mutex};
            ++m.stats.packets_read;
        }

        if (m.pkt->stream_index == m.video_index) {
            handle_video_packet(network);
        } else if (m.audio_index >= 0 && m.pkt->stream_index == m.audio_index) {
            handle_audio_packet();
        }

        av_packet_unref(m.pkt);
    }
}

void MediaSource::handle_video_packet(bool network) {
    auto& m = *impl_;

    // Feed the pre-roll buffer FIRST, at full stream rate and before any
    // throttling. The clip we export later must be complete video, including
    // the frames we never bothered to analyse.
    if (cb_.on_packet) {
        EncodedPacket ep;
        ep.data.assign(m.pkt->data, m.pkt->data + m.pkt->size);
        ep.pts         = m.pkt->pts;
        ep.dts         = m.pkt->dts;
        ep.duration    = m.pkt->duration;
        ep.keyframe    = (m.pkt->flags & AV_PKT_FLAG_KEY) != 0;
        ep.received_at = Clock::now();
        cb_.on_packet(std::move(ep));
    }

    // Pace local files to their natural frame rate. Without this a 30 fps
    // recording is consumed at hundreds of fps, the pipeline never feels
    // realistic pressure, and every latency number measured is a fantasy.
    if (!network && cfg_.realtime_file_playback && m.pkt->pts != AV_NOPTS_VALUE) {
        const AVRational tb = m.fmt->streams[m.video_index]->time_base;
        if (m.first_frame_pts == AV_NOPTS_VALUE) {
            m.first_frame_pts  = m.pkt->pts;
            m.first_frame_wall = Clock::now();
        } else {
            const double stream_elapsed =
                static_cast<double>(m.pkt->pts - m.first_frame_pts) * av_q2d(tb);
            const double wall_elapsed =
                std::chrono::duration<double>(Clock::now() - m.first_frame_wall).count();
            const double ahead = stream_elapsed - wall_elapsed;
            if (ahead > 0.001 && ahead < 5.0) {
                std::this_thread::sleep_for(std::chrono::duration<double>{ahead});
            }
        }
    }

    int rc = avcodec_send_packet(m.vdec, m.pkt);
    if (rc < 0 && rc != AVERROR(EAGAIN)) {
        const std::lock_guard lock{m.mutex};
        ++m.stats.decode_errors;
        return;
    }

    while (avcodec_receive_frame(m.vdec, m.vframe) == 0) {
        const TimePoint now = Clock::now();
        {
            const std::lock_guard lock{m.mutex};
            ++m.stats.frames_decoded;
        }

        // ---- The frame-rate throttle --------------------------------------
        //
        // We MUST decode every frame: compressed video is a chain in which most
        // frames are described as a difference from the one before, so skipping
        // a decode corrupts everything downstream of it.
        //
        // But we do NOT have to convert and analyse every frame, and colour
        // conversion plus rescaling is a large share of the per-frame cost. So
        // the throttle sits exactly here — after decode, before conversion.
        const double min_interval_ms =
            1000.0 / static_cast<double>(std::max(1, cfg_.target_fps));

        if (ms_between(m.last_emit, now) < min_interval_ms) {
            const std::lock_guard lock{m.mutex};
            ++m.stats.frames_skipped;
            continue;
        }
        m.last_emit = now;

        {
            metrics::ScopedTimer timer{metrics::histogram("ingest.convert")};

            std::uint8_t* dst[4]      = {m.bgr.data, nullptr, nullptr, nullptr};
            int           dst_step[4] = {static_cast<int>(m.bgr.step[0]), 0, 0, 0};

            sws_scale(m.sws, m.vframe->data, m.vframe->linesize, 0,
                      m.vdec->height, dst, dst_step);
        }

        if (cb_.on_video) {
            Frame f;
            f.stream_id   = cfg_.id;
            f.captured_at = now;

            if (m.vframe->pts != AV_NOPTS_VALUE) {
                const AVRational tb = m.fmt->streams[m.video_index]->time_base;
                f.pts_us = static_cast<std::int64_t>(
                    static_cast<double>(m.vframe->pts) * av_q2d(tb) * 1e6);
            }

            // clone() because m.bgr is reused for the very next frame. Handing
            // out a shallow reference would let the decoder overwrite the
            // pixels while the detector is still reading them — a data race
            // that shows up as occasional impossible detections.
            f.bgr = m.bgr.clone();

            {
                const std::lock_guard lock{m.mutex};
                f.seq = m.stats.frames_emitted++;
            }

            cb_.on_video(std::move(f));
        }

        metrics::counter("ingest.frames_emitted").inc();
    }
}

void MediaSource::handle_audio_packet() {
    auto& m = *impl_;

    if (avcodec_send_packet(m.adec, m.pkt) < 0) {
        return;
    }

    while (avcodec_receive_frame(m.adec, m.aframe) == 0) {
        // Account for samples the resampler is still holding internally, or the
        // output buffer will occasionally be one sample short and swr_convert
        // will silently truncate.
        const int max_out = static_cast<int>(
            av_rescale_rnd(swr_get_delay(m.swr, m.adec->sample_rate) +
                               m.aframe->nb_samples,
                           kAudioRate, m.adec->sample_rate, AV_ROUND_UP));

        if (max_out <= 0) {
            continue;
        }

        m.audio_buf.resize(static_cast<std::size_t>(max_out) * sizeof(float));
        std::uint8_t* out_ptr = m.audio_buf.data();

        const int converted =
            swr_convert(m.swr, &out_ptr, max_out,
                        const_cast<const std::uint8_t**>(m.aframe->data),
                        m.aframe->nb_samples);

        if (converted <= 0 || !cb_.on_audio) {
            continue;
        }

        AudioChunk chunk;
        chunk.stream_id   = cfg_.id;
        chunk.captured_at = Clock::now();
        chunk.sample_rate = kAudioRate;

        const auto* fp = reinterpret_cast<const float*>(m.audio_buf.data());
        chunk.samples.assign(fp, fp + converted);

        cb_.on_audio(std::move(chunk));

        {
            const std::lock_guard lock{m.mutex};
            ++m.stats.audio_chunks;
        }
        metrics::counter("ingest.audio_chunks").inc();
    }
}

}  // namespace argus::ingest
