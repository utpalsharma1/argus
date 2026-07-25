// ---------------------------------------------------------------------------
// argus_calibrate — teach Argus the geometry of a camera's floor.
//
// This is the two-minute setup step that turns pixel measurements into metres,
// and it is what makes the same detection thresholds work on every camera.
//
// HOW TO USE IT
//
//   1. Point it at a camera or a recording. It grabs a frame.
//   2. Click FOUR points on the floor, in order, going around a rectangle:
//        top-left, top-right, bottom-right, bottom-left
//      Anything on the floor with known dimensions works — a parking bay, floor
//      tiles, a doorway, or just tape-measure four corners.
//   3. Type the real-world width and depth of that rectangle in metres.
//   4. It computes the homography, reports the accuracy, draws a one-metre grid
//      so you can sanity-check it by eye, and prints JSON to paste into config.
//
// THINGS THAT GO WRONG, and what they look like:
//
//   * Clicking something not on the floor (a windowsill, a person's head).
//     Shows up as a high reprojection error and a visibly skewed grid.
//   * Nearly-collinear points — four corners of a long thin strip. The maths
//     becomes ill-conditioned; the tool refuses rather than emitting nonsense.
//   * Points too close together. The homography then extrapolates wildly
//     outside that small region. Spread them across the area you care about.
//
// The drawn grid is the real check. If the metre squares look like metre
// squares receding into the distance, the calibration is good.
// ---------------------------------------------------------------------------
#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include "argus/core/config.hpp"
#include "argus/core/log.hpp"
#include "argus/geometry/ground_plane.hpp"

using namespace argus;

namespace {

struct ClickState {
    std::vector<cv::Point> points;
    cv::Mat                display;
    cv::Mat                original;
};

void redraw(ClickState& st) {
    st.original.copyTo(st.display);

    static const char* kLabels[] = {"1 top-left", "2 top-right",
                                    "3 bottom-right", "4 bottom-left"};

    for (std::size_t i = 0; i < st.points.size(); ++i) {
        cv::circle(st.display, st.points[i], 6, cv::Scalar{60, 60, 240},
                   cv::FILLED, cv::LINE_AA);
        cv::circle(st.display, st.points[i], 9, cv::Scalar{255, 255, 255}, 1,
                   cv::LINE_AA);

        if (i < 4) {
            cv::putText(st.display, kLabels[i],
                        cv::Point{st.points[i].x + 12, st.points[i].y - 8},
                        cv::FONT_HERSHEY_SIMPLEX, 0.5, cv::Scalar{255, 255, 255}, 1,
                        cv::LINE_AA);
        }

        if (i > 0) {
            cv::line(st.display, st.points[i - 1], st.points[i],
                     cv::Scalar{80, 220, 100}, 2, cv::LINE_AA);
        }
    }

    if (st.points.size() == 4) {
        cv::line(st.display, st.points[3], st.points[0],
                 cv::Scalar{80, 220, 100}, 2, cv::LINE_AA);
    }

    const std::string hint =
        st.points.size() < 4
            ? "click point " + std::to_string(st.points.size() + 1) +
                  " of 4 on the FLOOR   [u]ndo  [r]eset  [q]uit"
            : "4 points set — press ENTER to continue   [u]ndo  [r]eset";

    cv::rectangle(st.display, cv::Rect{0, 0, st.display.cols, 28},
                  cv::Scalar{30, 30, 30}, cv::FILLED);
    cv::putText(st.display, hint, cv::Point{8, 19}, cv::FONT_HERSHEY_SIMPLEX, 0.5,
                cv::Scalar{245, 245, 245}, 1, cv::LINE_AA);
}

void on_mouse(int event, int x, int y, int /*flags*/, void* userdata) {
    auto* st = static_cast<ClickState*>(userdata);
    if (event == cv::EVENT_LBUTTONDOWN && st->points.size() < 4) {
        st->points.emplace_back(x, y);
        redraw(*st);
    }
}

/// Grab a single frame from any URL libav can open. Deliberately not using
/// cv::VideoCapture, for the same reasons as the main pipeline.
bool grab_frame(const std::string& url, cv::Mat& out) {
    av_log_set_level(AV_LOG_ERROR);
    avformat_network_init();

    AVFormatContext* fmt = nullptr;
    AVDictionary*    opts = nullptr;
    av_dict_set(&opts, "rtsp_transport", "tcp", 0);
    av_dict_set(&opts, "stimeout", "5000000", 0);

    int rc = avformat_open_input(&fmt, url.c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (rc < 0) {
        std::cerr << "cannot open " << url << "\n";
        return false;
    }

    bool ok = false;

    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1,
                                           nullptr, 0);
        if (vi >= 0) {
            const AVCodec* dec = avcodec_find_decoder(fmt->streams[vi]->codecpar->codec_id);
            AVCodecContext* ctx = avcodec_alloc_context3(dec);
            avcodec_parameters_to_context(ctx, fmt->streams[vi]->codecpar);

            if (avcodec_open2(ctx, dec, nullptr) >= 0) {
                AVPacket* pkt = av_packet_alloc();
                AVFrame*  frm = av_frame_alloc();

                // Skip the first few frames: cameras often deliver a couple of
                // grey or half-decoded frames immediately after connecting, and
                // calibrating against one of those would be miserable.
                int skipped = 0;

                while (!ok && av_read_frame(fmt, pkt) >= 0) {
                    if (pkt->stream_index == vi &&
                        avcodec_send_packet(ctx, pkt) >= 0) {
                        while (avcodec_receive_frame(ctx, frm) == 0) {
                            if (++skipped < 5) {
                                continue;
                            }
                            out.create(ctx->height, ctx->width, CV_8UC3);
                            SwsContext* sws = sws_getContext(
                                ctx->width, ctx->height, ctx->pix_fmt,
                                ctx->width, ctx->height, AV_PIX_FMT_BGR24,
                                SWS_BILINEAR, nullptr, nullptr, nullptr);
                            if (sws != nullptr) {
                                std::uint8_t* dst[4]      = {out.data, nullptr,
                                                             nullptr, nullptr};
                                int           dst_step[4] = {
                                    static_cast<int>(out.step[0]), 0, 0, 0};
                                sws_scale(sws, frm->data, frm->linesize, 0,
                                          ctx->height, dst, dst_step);
                                sws_freeContext(sws);
                                ok = true;
                            }
                            break;
                        }
                    }
                    av_packet_unref(pkt);
                }

                av_frame_free(&frm);
                av_packet_free(&pkt);
            }
            avcodec_free_context(&ctx);
        }
    }

    avformat_close_input(&fmt);
    return ok;
}

double ask_double(const std::string& prompt, double fallback) {
    std::cout << prompt << " [" << fallback << "]: " << std::flush;
    std::string line;
    std::getline(std::cin, line);
    if (line.empty()) {
        return fallback;
    }
    try {
        return std::stod(line);
    } catch (...) {
        return fallback;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cout << R"(
argus_calibrate — ground-plane calibration

USAGE
    argus_calibrate <rtsp-url-or-video-file>

Click four points on the floor forming a rectangle, give its real dimensions,
and this prints the JSON to paste into your camera's "ground_plane" block.

)" << std::flush;
        return 2;
    }

    log::set_level(log::Level::Warn);

    const std::string url = argv[1];

    std::cout << "\ngrabbing a frame from " << url << " ...\n";

    ClickState st;
    if (!grab_frame(url, st.original)) {
        std::cerr << "failed to grab a frame\n";
        return 1;
    }
    std::cout << "got " << st.original.cols << "x" << st.original.rows << "\n\n";

    std::cout << "Click FOUR points on the floor, going around a rectangle:\n";
    std::cout << "  1. top-left      2. top-right\n";
    std::cout << "  3. bottom-right  4. bottom-left\n\n";
    std::cout << "Pick something whose real size you know — a parking bay, floor\n";
    std::cout << "tiles, a doorway. Spread the points across the area you care\n";
    std::cout << "about; four corners of a small patch calibrate only that patch.\n\n";

    const std::string win = "argus calibrate";
    cv::namedWindow(win, cv::WINDOW_NORMAL);
    cv::resizeWindow(win, std::min(1280, st.original.cols),
                     std::min(720, st.original.rows));
    cv::setMouseCallback(win, on_mouse, &st);

    redraw(st);

    while (true) {
        cv::imshow(win, st.display);
        const int key = cv::waitKey(30);

        if (key == 'q' || key == 27) {
            return 0;
        }
        if (key == 'u' && !st.points.empty()) {
            st.points.pop_back();
            redraw(st);
        }
        if (key == 'r') {
            st.points.clear();
            redraw(st);
        }
        if ((key == 13 || key == 10) && st.points.size() == 4) {
            break;
        }
    }

    // ---- Real-world dimensions --------------------------------------------
    std::cout << "\nNow the real-world size of that rectangle.\n";
    const double width_m = ask_double("  width  (metres, left-to-right edge)", 4.0);
    const double depth_m = ask_double("  depth  (metres, near-to-far edge)", 3.0);

    // World coordinates: origin at the near-left corner, x to the right,
    // y away from the camera. Any consistent frame works; this one makes the
    // numbers easy to reason about.
    std::vector<GroundPointPair> pairs(4);
    pairs[0].image = PixelPoint{static_cast<float>(st.points[0].x),
                                static_cast<float>(st.points[0].y)};
    pairs[0].world = GroundPoint{0.0, depth_m};          // far-left

    pairs[1].image = PixelPoint{static_cast<float>(st.points[1].x),
                                static_cast<float>(st.points[1].y)};
    pairs[1].world = GroundPoint{width_m, depth_m};      // far-right

    pairs[2].image = PixelPoint{static_cast<float>(st.points[2].x),
                                static_cast<float>(st.points[2].y)};
    pairs[2].world = GroundPoint{width_m, 0.0};          // near-right

    pairs[3].image = PixelPoint{static_cast<float>(st.points[3].x),
                                static_cast<float>(st.points[3].y)};
    pairs[3].world = GroundPoint{0.0, 0.0};              // near-left

    GroundPlaneConfig gp_cfg;
    gp_cfg.enabled         = true;
    gp_cfg.correspondences = pairs;

    geometry::GroundPlane plane{gp_cfg};

    if (!plane.calibrated()) {
        std::cerr << "\ncalibration failed — the four points are probably "
                     "collinear or nearly so. Pick corners that form a proper "
                     "rectangle.\n";
        return 1;
    }

    const double err = plane.reprojection_error_m();

    std::cout << "\n  calibrated. RMS reprojection error: " << std::fixed
              << std::setprecision(3) << err << " m\n";
    if (err < 0.15) {
        std::cout << "  quality: good\n";
    } else if (err < 0.5) {
        std::cout << "  quality: usable, but check your clicks\n";
    } else {
        std::cout << "  quality: POOR — is every point actually on the floor, "
                     "and are the dimensions right?\n";
    }

    // ---- Draw a one-metre grid so it can be checked by eye -----------------
    cv::Mat grid;
    st.original.copyTo(grid);

    for (double x = -2.0; x <= width_m + 2.0; x += 1.0) {
        for (double y = -1.0; y <= depth_m + 4.0; y += 1.0) {
            const auto p = plane.to_image(GroundPoint{x, y});
            if (!p) {
                continue;
            }
            const cv::Point pt{static_cast<int>(p->x), static_cast<int>(p->y)};
            if (pt.x < 0 || pt.y < 0 || pt.x >= grid.cols || pt.y >= grid.rows) {
                continue;
            }

            const auto right = plane.to_image(GroundPoint{x + 1.0, y});
            const auto down  = plane.to_image(GroundPoint{x, y + 1.0});

            if (right) {
                cv::line(grid, pt,
                         cv::Point{static_cast<int>(right->x),
                                   static_cast<int>(right->y)},
                         cv::Scalar{200, 200, 80}, 1, cv::LINE_AA);
            }
            if (down) {
                cv::line(grid, pt,
                         cv::Point{static_cast<int>(down->x),
                                   static_cast<int>(down->y)},
                         cv::Scalar{200, 200, 80}, 1, cv::LINE_AA);
            }
        }
    }

    cv::putText(grid, "1-metre grid — do these look like metre squares?",
                cv::Point{10, 24}, cv::FONT_HERSHEY_SIMPLEX, 0.6,
                cv::Scalar{255, 255, 255}, 2, cv::LINE_AA);

    cv::imshow(win, grid);
    std::cout << "\n  A one-metre grid is now drawn on the frame. If the squares\n";
    std::cout << "  look like real metre squares receding into the distance, the\n";
    std::cout << "  calibration is good. Press any key to print the config.\n";
    cv::waitKey(0);
    cv::destroyAllWindows();

    // ---- Emit the config ---------------------------------------------------
    std::ostringstream json;
    json << std::fixed << std::setprecision(1);
    json << "\n\"ground_plane\": {\n";
    json << "  \"enabled\": true,\n";
    json << "  \"correspondences\": [\n";
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        json << "    {\"image\": [" << pairs[i].image.x << ", " << pairs[i].image.y
             << "], \"world\": [" << std::setprecision(2) << pairs[i].world.x
             << ", " << pairs[i].world.y << "]}"
             << (i + 1 < pairs.size() ? "," : "") << "\n";
        json << std::setprecision(1);
    }
    json << "  ],\n";
    json << "  \"max_valid_distance_m\": 60.0,\n";
    json << "  \"assumed_person_height_m\": 1.70\n";
    json << "}\n";

    std::cout << "\n  Paste this into the camera's entry in config/argus.json:\n";
    std::cout << json.str() << "\n";

    return 0;
}
