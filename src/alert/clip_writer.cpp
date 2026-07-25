#include "argus/alert/clip_writer.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

#include "argus/core/log.hpp"
#include "argus/core/metrics.hpp"

namespace fs = std::filesystem;

namespace argus::alert {
namespace {

constexpr const char* kMod = "clip";

std::string av_err(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buf, sizeof(buf));
    return std::string{buf};
}

}  // namespace

// ---------------------------------------------------------------------------
// PreRollBuffer
// ---------------------------------------------------------------------------
PreRollBuffer::PreRollBuffer(double seconds, double est_fps)
    : buffer_{static_cast<std::size_t>(
          std::max(30.0, seconds * std::max(1.0, est_fps) * 1.5))} {
    // The 1.5x margin covers variable frame rates and B-frame reordering. Since
    // each slot holds a pointer-sized vector rather than a decoded image,
    // over-provisioning is nearly free.
}

void PreRollBuffer::push(ingest::EncodedPacket packet) {
    buffer_.push(std::move(packet));
}

std::vector<ingest::EncodedPacket> PreRollBuffer::snapshot_playable() const {
    // Rewind to the last keyframe. Starting anywhere else produces a file that
    // opens, reports the right duration, and renders grey mush.
    // The EARLIEST keyframe, so the clip spans as much of the buffer as it
    // legally can. Taking the most recent one also produces a playable file,
    // but a very short one — it discards the run-up the buffer exists to hold.
    auto packets = buffer_.snapshot_from_first_boundary(
        [](const ingest::EncodedPacket& p) { return p.keyframe; });

    if (packets.empty()) {
        LOG_WARN(kMod, "no keyframe in the pre-roll buffer — the camera's "
                       "keyframe interval is longer than the buffer. Reduce the "
                       "camera's GOP size or increase alert.preroll_s.");
    }
    return packets;
}

void PreRollBuffer::clear() { buffer_.clear(); }

std::size_t PreRollBuffer::size() const { return buffer_.size(); }

std::size_t PreRollBuffer::bytes() const {
    std::size_t total = 0;
    for (const auto& p : buffer_.snapshot()) {
        total += p.data.size();
    }
    return total;
}

// ---------------------------------------------------------------------------
// ClipWriter
// ---------------------------------------------------------------------------
ClipWriter::ClipWriter(AlertConfig cfg) : cfg_{std::move(cfg)} {
    std::error_code ec;
    fs::create_directories(cfg_.clip_directory, ec);
    if (ec) {
        LOG_ERROR(kMod, "cannot create clip directory '" << cfg_.clip_directory
                                                         << "': " << ec.message());
    }
}

ClipWriter::~ClipWriter() = default;

std::string ClipWriter::make_path(const Alert& alert,
                                  const std::string& camera_name) const {
    const std::time_t t = WallClock::to_time_t(alert.wall_time);
    std::tm tm_buf{};
#if defined(_WIN32)
    ::localtime_s(&tm_buf, &t);
#else
    ::localtime_r(&t, &tm_buf);
#endif

    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &tm_buf);

    // Sanitise the camera name — it comes from a config file a human wrote, and
    // a space or a slash in a filename causes trouble later.
    std::string safe_name;
    for (const char c : camera_name) {
        safe_name += (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-')
                         ? c
                         : '_';
    }

    std::ostringstream oss;
    oss << cfg_.clip_directory << "/" << stamp << "_" << safe_name << "_"
        << to_string(alert.severity) << ".mp4";
    return oss.str();
}

bool ClipWriter::write(const std::vector<ingest::EncodedPacket>& packets,
                       const ingest::CodecInfo&                  codec,
                       const std::string&                        out_path) {
    if (packets.empty()) {
        LOG_WARN(kMod, "nothing to write — empty packet list");
        return false;
    }
    if (!codec.valid) {
        LOG_WARN(kMod, "codec parameters unavailable — cannot write clip");
        return false;
    }

    metrics::ScopedTimer timer{metrics::histogram("alert.clip_write")};

    AVFormatContext* ofmt = nullptr;
    int rc = avformat_alloc_output_context2(&ofmt, nullptr, "mp4", out_path.c_str());
    if (rc < 0 || ofmt == nullptr) {
        LOG_ERROR(kMod, "cannot create output context: " << av_err(rc));
        return false;
    }

    // RAII-ish cleanup for every exit path below.
    struct Cleanup {
        AVFormatContext* ctx;
        bool             header_written{false};
        ~Cleanup() {
            if (ctx != nullptr) {
                if ((ctx->oformat->flags & AVFMT_NOFILE) == 0 && ctx->pb != nullptr) {
                    avio_closep(&ctx->pb);
                }
                avformat_free_context(ctx);
            }
        }
    } cleanup{ofmt};

    AVStream* out_stream = avformat_new_stream(ofmt, nullptr);
    if (out_stream == nullptr) {
        LOG_ERROR(kMod, "cannot create output stream");
        return false;
    }

    // Describe the stream to the muxer. Because we are copying compressed data
    // rather than encoding it, these parameters must match the source exactly —
    // in particular `extradata`, which for H.264 holds the SPS and PPS headers
    // that tell a decoder how to interpret every subsequent frame. Omit it and
    // the file is unplayable.
    out_stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    out_stream->codecpar->codec_id   = static_cast<AVCodecID>(codec.codec_id);
    out_stream->codecpar->width      = codec.width;
    out_stream->codecpar->height     = codec.height;
    out_stream->codecpar->format     = AV_PIX_FMT_YUV420P;

    if (!codec.extradata.empty()) {
        out_stream->codecpar->extradata = static_cast<std::uint8_t*>(
            av_mallocz(codec.extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (out_stream->codecpar->extradata == nullptr) {
            LOG_ERROR(kMod, "out of memory copying codec extradata");
            return false;
        }
        std::copy(codec.extradata.begin(), codec.extradata.end(),
                  out_stream->codecpar->extradata);
        out_stream->codecpar->extradata_size =
            static_cast<int>(codec.extradata.size());
    }

    const AVRational src_tb{codec.time_base_num, codec.time_base_den};
    out_stream->time_base = src_tb;

    if ((ofmt->oformat->flags & AVFMT_NOFILE) == 0) {
        rc = avio_open(&ofmt->pb, out_path.c_str(), AVIO_FLAG_WRITE);
        if (rc < 0) {
            LOG_ERROR(kMod, "cannot open '" << out_path << "': " << av_err(rc));
            return false;
        }
    }

    // faststart moves the index to the front of the file so it can be played
    // before it has fully downloaded — which is what Telegram and any browser
    // need in order to preview it inline.
    AVDictionary* mux_opts = nullptr;
    av_dict_set(&mux_opts, "movflags", "+faststart", 0);

    rc = avformat_write_header(ofmt, &mux_opts);
    av_dict_free(&mux_opts);

    if (rc < 0) {
        LOG_ERROR(kMod, "cannot write header: " << av_err(rc));
        return false;
    }
    cleanup.header_written = true;

    // ---- Copy the packets --------------------------------------------------
    //
    // Timestamps are rebased so the clip starts at zero. Without this the
    // player sees a file that claims to begin four hours in, and most will
    // either refuse to play it or show a bizarre seek bar.
    const std::int64_t first_pts =
        (packets[0].pts != AV_NOPTS_VALUE) ? packets[0].pts : 0;

    std::size_t written = 0;
    std::int64_t last_dts = AV_NOPTS_VALUE;

    AVPacket* pkt = av_packet_alloc();
    if (pkt == nullptr) {
        return false;
    }

    for (const auto& src : packets) {
        av_packet_unref(pkt);

        if (av_new_packet(pkt, static_cast<int>(src.data.size())) < 0) {
            continue;
        }
        std::copy(src.data.begin(), src.data.end(), pkt->data);

        pkt->stream_index = 0;
        pkt->pts = (src.pts != AV_NOPTS_VALUE) ? src.pts - first_pts : AV_NOPTS_VALUE;
        pkt->dts = (src.dts != AV_NOPTS_VALUE) ? src.dts - first_pts : pkt->pts;
        pkt->duration = src.duration;
        pkt->flags = src.keyframe ? AV_PKT_FLAG_KEY : 0;

        // Muxers reject non-monotonic decode timestamps outright. Reordered
        // B-frames and a rebased origin can produce them, so we nudge any
        // offender forward by one tick rather than losing the packet.
        if (last_dts != AV_NOPTS_VALUE && pkt->dts != AV_NOPTS_VALUE &&
            pkt->dts <= last_dts) {
            pkt->dts = last_dts + 1;
            if (pkt->pts != AV_NOPTS_VALUE && pkt->pts < pkt->dts) {
                pkt->pts = pkt->dts;
            }
        }
        last_dts = pkt->dts;

        rc = av_interleaved_write_frame(ofmt, pkt);
        if (rc < 0) {
            LOG_WARN(kMod, "packet write failed: " << av_err(rc));
            continue;
        }
        ++written;
    }

    av_packet_free(&pkt);

    rc = av_write_trailer(ofmt);
    if (rc < 0) {
        LOG_ERROR(kMod, "cannot write trailer: " << av_err(rc));
        return false;
    }

    std::error_code ec;
    const auto size_bytes = fs::file_size(out_path, ec);

    LOG_INFO(kMod, "wrote " << out_path << " (" << written << " packets, "
                            << (ec ? 0 : size_bytes / 1024) << " KB)");

    metrics::counter("alert.clips_written").inc();

    enforce_storage_limit();
    return written > 0;
}

void ClipWriter::enforce_storage_limit() const {
    std::error_code ec;
    if (!fs::exists(cfg_.clip_directory, ec)) {
        return;
    }

    struct Entry {
        fs::path            path;
        std::uintmax_t      size;
        fs::file_time_type  mtime;
    };

    std::vector<Entry> entries;
    std::uintmax_t total = 0;

    for (const auto& e : fs::directory_iterator{cfg_.clip_directory, ec}) {
        if (ec || !e.is_regular_file(ec)) {
            continue;
        }
        if (e.path().extension() != ".mp4") {
            continue;
        }
        const auto sz = e.file_size(ec);
        if (ec) {
            continue;
        }
        entries.push_back(Entry{e.path(), sz, e.last_write_time(ec)});
        total += sz;
    }

    const auto limit =
        static_cast<std::uintmax_t>(cfg_.max_clip_storage_gb * 1024.0 * 1024.0 * 1024.0);

    if (total <= limit) {
        return;
    }

    // Oldest first, then delete until we are back under the limit. A security
    // system that fills its own disk and then stops recording has failed in the
    // most embarrassing way possible, so this runs on every write rather than
    // on a schedule somebody might forget to set up.
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.mtime < b.mtime; });

    for (const auto& e : entries) {
        if (total <= limit) {
            break;
        }
        if (fs::remove(e.path, ec)) {
            total -= e.size;
            LOG_INFO(kMod, "storage limit: removed " << e.path.filename().string());
            metrics::counter("alert.clips_pruned").inc();
        }
    }
}

}  // namespace argus::alert
