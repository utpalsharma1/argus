// ---------------------------------------------------------------------------
// argus/alert/clip_writer.hpp
//
// Exporting the video clip that accompanies an alert — including the seconds
// BEFORE the trigger.
//
// Plain English: an alert that says "something happened on camera 3" is a
// chore. An alert that arrives with fifteen seconds of video showing how the
// situation developed is actionable — the guard understands what they are
// walking into before they get there.
//
// The pre-roll is the interesting part. When an alert fires, the interesting
// footage is already in the past. So Argus continuously keeps the last N
// seconds of every camera in memory, like a dashcam recording over itself.
//
// THE DESIGN DECISION THAT MAKES THIS AFFORDABLE:
//
// We buffer COMPRESSED packets, not decoded frames.
//
//     10 seconds of decoded 720p at 25 fps = 250 frames x 2.7 MB = ~675 MB
//     10 seconds of the same stream compressed at 1 Mbit/s        = ~1.3 MB
//
// A factor of five hundred. Buffering decoded frames for 8 cameras would need
// more RAM than the machine has; buffering compressed packets costs about
// 10 MB total. This is the single reason OpenCV's VideoCapture was unusable:
// it decodes and discards the compressed data, so the cheap option is gone
// before you ever see it.
//
// Writing the clip is then a REMUX, not a re-encode: the compressed packets are
// copied straight into an .mp4 container untouched. No decoding, no encoding,
// no quality loss, and it completes in milliseconds rather than seconds.
//
// ONE SUBTLETY THAT BREAKS NAIVE IMPLEMENTATIONS:
//
// Compressed video can only be decoded starting from a keyframe — a complete
// picture. Most frames only describe the DIFFERENCE from the frame before. If
// the clip starts mid-sequence, a player has nothing to apply those differences
// to and shows grey mush. So before exporting we rewind to the most recent
// keyframe, which is why the ring buffer needs a boundary-aware snapshot.
// ---------------------------------------------------------------------------
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "argus/core/config.hpp"
#include "argus/core/ring_buffer.hpp"
#include "argus/core/types.hpp"
#include "argus/ingest/media_source.hpp"

namespace argus::alert {

/// Rolling buffer of compressed video packets for one camera.
class PreRollBuffer {
public:
    /// @param seconds  how much history to retain
    /// @param est_fps  used to size the ring; over-estimating costs a little
    ///                 memory, under-estimating loses history
    PreRollBuffer(double seconds, double est_fps);

    void push(ingest::EncodedPacket packet);

    /// Snapshot the history, trimmed to start at the most recent keyframe.
    /// Empty if no keyframe is buffered (which means the camera's keyframe
    /// interval is longer than our buffer — worth logging, since it makes clips
    /// impossible).
    [[nodiscard]] std::vector<ingest::EncodedPacket> snapshot_playable() const;

    void clear();
    [[nodiscard]] std::size_t size() const;

    /// Approximate memory currently held, in bytes. Reported as a metric so an
    /// operator can see what the buffers actually cost.
    [[nodiscard]] std::size_t bytes() const;

private:
    RingBufferMT<ingest::EncodedPacket> buffer_;
};

/// Writes compressed packets into a playable container file.
class ClipWriter {
public:
    explicit ClipWriter(AlertConfig cfg);
    ~ClipWriter();

    ClipWriter(const ClipWriter&)            = delete;
    ClipWriter& operator=(const ClipWriter&) = delete;

    /// Remux packets into an .mp4.
    ///
    /// @param packets    compressed video, starting at a keyframe
    /// @param codec      stream parameters captured at connect time
    /// @param out_path   destination file
    /// @return true on success
    [[nodiscard]] bool write(const std::vector<ingest::EncodedPacket>& packets,
                             const ingest::CodecInfo&                  codec,
                             const std::string&                        out_path);

    /// Build a descriptive filename: clips/2026-07-25_23-41-23_cam3_HIGH.mp4
    [[nodiscard]] std::string make_path(const Alert& alert,
                                        const std::string& camera_name) const;

    /// Delete the oldest clips until the directory is under the size limit.
    /// Called after every write, so disk usage is bounded without a cron job.
    void enforce_storage_limit() const;

private:
    AlertConfig cfg_;
};

}  // namespace argus::alert
