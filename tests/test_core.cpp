// ---------------------------------------------------------------------------
// Tests for the core infrastructure: queues, ring buffers, geometry primitives,
// and the configuration validator.
// ---------------------------------------------------------------------------
#include "test_framework.hpp"

#include <thread>

#include "argus/core/bounded_queue.hpp"
#include "argus/core/config.hpp"
#include "argus/core/ring_buffer.hpp"
#include "argus/core/types.hpp"

using namespace argus;

// ---------------------------------------------------------------------------
// BBox
// ---------------------------------------------------------------------------
TEST("bbox: iou of identical boxes is 1") {
    const BBox a{10, 10, 100, 100};
    CHECK_NEAR(a.iou(a), 1.0, 1e-5);
}

TEST("bbox: iou of disjoint boxes is 0") {
    const BBox a{0, 0, 10, 10};
    const BBox b{100, 100, 10, 10};
    CHECK_NEAR(a.iou(b), 0.0, 1e-9);
}

TEST("bbox: iou of half-overlapping boxes") {
    // Two 10x10 boxes offset by 5 horizontally: intersection 5x10 = 50,
    // union = 100 + 100 - 50 = 150, so IoU = 1/3.
    const BBox a{0, 0, 10, 10};
    const BBox b{5, 0, 10, 10};
    CHECK_NEAR(a.iou(b), 50.0 / 150.0, 1e-5);
}

TEST("bbox: feet point is bottom centre, not centre") {
    const BBox a{100, 50, 40, 160};
    const PixelPoint feet = a.feet();
    CHECK_NEAR(feet.x, 120.0, 1e-4);
    CHECK_NEAR(feet.y, 210.0, 1e-4);

    // The distinction that matters: the centre is 80 pixels higher, which on a
    // tilted camera puts the person metres away from where they really are.
    const PixelPoint centre = a.center();
    CHECK_NEAR(centre.y, 130.0, 1e-4);
    CHECK_GT(feet.y, centre.y);
}

TEST("bbox: clip_to keeps the box inside the image") {
    BBox a{-20, -30, 100, 100};
    a.clip_to(640, 480);
    CHECK_NEAR(a.x, 0.0, 1e-6);
    CHECK_NEAR(a.y, 0.0, 1e-6);
    CHECK_NEAR(a.w, 80.0, 1e-6);
    CHECK_NEAR(a.h, 70.0, 1e-6);
}

// ---------------------------------------------------------------------------
// RingBuffer
// ---------------------------------------------------------------------------
TEST("ring buffer: overwrites oldest when full") {
    RingBuffer<int> rb{3};
    rb.push(1);
    rb.push(2);
    rb.push(3);
    CHECK_EQ(rb.size(), std::size_t{3});

    rb.push(4);  // evicts 1
    CHECK_EQ(rb.size(), std::size_t{3});
    CHECK_EQ(rb.evicted(), std::size_t{1});

    const auto snap = rb.snapshot();
    CHECK_EQ(snap.size(), std::size_t{3});
    CHECK_EQ(snap[0], 2);
    CHECK_EQ(snap[1], 3);
    CHECK_EQ(snap[2], 4);
}

TEST("ring buffer: memory is bounded no matter how much is pushed") {
    RingBuffer<int> rb{10};
    for (int i = 0; i < 100000; ++i) {
        rb.push(i);
    }
    CHECK_EQ(rb.size(), std::size_t{10});
    CHECK_EQ(rb.capacity(), std::size_t{10});
    CHECK_EQ(*rb.newest(), 99999);
    CHECK_EQ(*rb.oldest(), 99990);
}

TEST("ring buffer: clip starts at the EARLIEST keyframe, keeping maximum span") {
    // Exactly the pre-roll clip case, and the scene of a real bug.
    //
    // A clip must start at a keyframe or it renders as grey mush. The first
    // version satisfied that by taking the MOST RECENT keyframe — which played
    // correctly, and threw away nearly all the buffered footage. In production
    // it turned a 14-second buffer into a 3.8-second clip that ended before the
    // incident it was meant to show.
    //
    // Correct choice: the earliest keyframe. Still playable, maximum span.
    RingBufferMT<std::pair<int, bool>> rb{10};
    rb.push({1, true});    // keyframe  <- the clip must start HERE
    rb.push({2, false});
    rb.push({3, false});
    rb.push({4, true});    // keyframe  <- not here
    rb.push({5, false});
    rb.push({6, false});

    const auto clip = rb.snapshot_from_first_boundary(
        [](const std::pair<int, bool>& p) { return p.second; });

    CHECK_EQ(clip.size(), std::size_t{6});   // everything, not just the tail
    CHECK_EQ(clip[0].first, 1);
    CHECK(clip[0].second);                   // and it still starts on a keyframe
}

TEST("ring buffer: leading non-keyframes are discarded") {
    // A rolling window usually begins mid-sequence. Those leading frames cannot
    // be decoded and must be dropped, even though it costs some history.
    RingBufferMT<std::pair<int, bool>> rb{10};
    rb.push({1, false});   // mid-sequence, unusable
    rb.push({2, false});
    rb.push({3, true});    // first keyframe
    rb.push({4, false});

    const auto clip = rb.snapshot_from_first_boundary(
        [](const std::pair<int, bool>& p) { return p.second; });

    CHECK_EQ(clip.size(), std::size_t{2});
    CHECK_EQ(clip[0].first, 3);
}

TEST("ring buffer: no boundary yields an empty clip rather than a broken one") {
    RingBufferMT<std::pair<int, bool>> rb{4};
    rb.push({1, false});
    rb.push({2, false});

    const auto clip = rb.snapshot_from_first_boundary(
        [](const std::pair<int, bool>& p) { return p.second; });

    CHECK(clip.empty());
}

// ---------------------------------------------------------------------------
// BoundedQueue
// ---------------------------------------------------------------------------
TEST("queue: drop-oldest keeps the newest items under overload") {
    BoundedQueue<int> q{3, OverflowPolicy::DropOldest};
    for (int i = 1; i <= 6; ++i) {
        q.push(i);
    }

    CHECK_EQ(q.size(), std::size_t{3});
    CHECK_EQ(q.dropped(), std::uint64_t{3});

    // The freshest three survive. This is the whole point: under overload we
    // analyse recent frames, not a growing backlog of stale ones.
    CHECK_EQ(*q.pop(), 4);
    CHECK_EQ(*q.pop(), 5);
    CHECK_EQ(*q.pop(), 6);
}

TEST("queue: drop-newest keeps the earliest items") {
    BoundedQueue<int> q{2, OverflowPolicy::DropNewest};
    q.push(1);
    q.push(2);
    CHECK(!q.push(3));  // rejected

    CHECK_EQ(*q.pop(), 1);
    CHECK_EQ(*q.pop(), 2);
}

TEST("queue: close wakes blocked consumers and drains what remains") {
    BoundedQueue<int> q{4};
    q.push(1);
    q.push(2);

    std::thread consumer{[&q] {
        // Should read both items, then see nullopt after close.
        CHECK_EQ(*q.pop(), 1);
        CHECK_EQ(*q.pop(), 2);
        CHECK(!q.pop().has_value());
    }};

    std::this_thread::sleep_for(std::chrono::milliseconds{40});
    q.close();
    consumer.join();
}

TEST("queue: peak depth is tracked") {
    BoundedQueue<int> q{8};
    for (int i = 0; i < 5; ++i) {
        q.push(i);
    }
    CHECK_EQ(q.peak_depth(), std::size_t{5});
    (void)q.pop();
    (void)q.pop();
    // Peak is a high-water mark, so it does not fall back.
    CHECK_EQ(q.peak_depth(), std::size_t{5});
}

// ---------------------------------------------------------------------------
// Config validation
// ---------------------------------------------------------------------------
TEST("config: hysteresis thresholds must not be inverted") {
    // The single most important invariant in the config. If clear >= raise
    // there is no deadband and alerts chatter.
    Config cfg;
    cfg.streams.push_back(StreamConfig{});
    cfg.streams[0].url = "file.mp4";

    cfg.fusion.raise_threshold = 0.5F;
    cfg.fusion.clear_threshold = 0.5F;

    const auto problems = cfg.validate();

    bool found = false;
    for (const auto& p : problems) {
        if (p.find("clear_threshold") != std::string::npos) {
            found = true;
        }
    }
    CHECK(found);
}

TEST("config: valid configuration reports no problems") {
    Config cfg;
    StreamConfig s;
    s.url  = "rtsp://example/stream";
    s.name = "cam";
    cfg.streams.push_back(s);

    const auto problems = cfg.validate();
    if (!problems.empty()) {
        std::ostringstream oss;
        for (const auto& p : problems) {
            oss << "\n          " << p;
        }
        FAIL_WITH("expected no problems, got:" << oss.str());
    }
}

TEST("config: detector input size must be a multiple of 32") {
    Config cfg;
    StreamConfig s;
    s.url = "x.mp4";
    cfg.streams.push_back(s);
    cfg.detector.input_size = 417;

    const auto problems = cfg.validate();
    bool found = false;
    for (const auto& p : problems) {
        if (p.find("input_size") != std::string::npos) {
            found = true;
        }
    }
    CHECK(found);
}

TEST("config: json round-trips through save and load") {
    Config cfg;
    StreamConfig s;
    s.id             = 3;
    s.name           = "north-gate";
    s.url            = "rtsp://cam/sub";
    s.target_fps     = 15;
    s.analysis_width = 800;
    cfg.streams.push_back(s);

    cfg.fusion.raise_threshold = 0.71F;
    cfg.rules.running_speed_mps = 3.7;

    const std::string json = cfg.to_json_string();
    const Config back = Config::from_json_string(json);

    CHECK_EQ(back.streams.size(), std::size_t{1});
    CHECK_EQ(back.streams[0].name, std::string{"north-gate"});
    CHECK_EQ(back.streams[0].target_fps, 15);
    CHECK_NEAR(back.fusion.raise_threshold, 0.71, 1e-5);
    CHECK_NEAR(back.rules.running_speed_mps, 3.7, 1e-9);
}

TEST("config: unknown fields are tolerated and defaults preserved") {
    // Forward compatibility: an older binary must not choke on a config written
    // by a newer one.
    const std::string json = R"({
        "system": {"log_level": "debug", "some_future_option": 42},
        "streams": [{"url": "a.mp4", "name": "a"}]
    })";

    const Config cfg = Config::from_json_string(json);
    CHECK_EQ(cfg.system.log_level, std::string{"debug"});
    CHECK_EQ(cfg.streams.size(), std::size_t{1});
    // Untouched fields keep their defaults.
    CHECK_EQ(cfg.streams[0].target_fps, 12);
}
