#include "argus/core/config.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "argus/core/log.hpp"

using json = nlohmann::json;

namespace argus {
namespace {

// ---------------------------------------------------------------------------
// Helpers
//
// Every field is optional in the file: if it is absent we keep the default from
// the struct definition. This means a minimal config listing only camera URLs
// is valid, and adding a new tunable never breaks existing config files.
// ---------------------------------------------------------------------------
template <typename T>
void read(const json& j, const char* key, T& out) {
    if (j.contains(key) && !j.at(key).is_null()) {
        try {
            out = j.at(key).get<T>();
        } catch (const std::exception& e) {
            throw std::runtime_error{std::string{"config field '"} + key +
                                     "' has the wrong type: " + e.what()};
        }
    }
}

Severity severity_from_string(const std::string& s) {
    if (s == "info")     return Severity::Info;
    if (s == "low")      return Severity::Low;
    if (s == "medium")   return Severity::Medium;
    if (s == "high")     return Severity::High;
    if (s == "critical") return Severity::Critical;
    throw std::runtime_error{"unknown severity '" + s +
                             "' (expected info|low|medium|high|critical)"};
}

const char* severity_to_string(Severity s) {
    switch (s) {
        case Severity::Info:     return "info";
        case Severity::Low:      return "low";
        case Severity::Medium:   return "medium";
        case Severity::High:     return "high";
        case Severity::Critical: return "critical";
    }
    return "low";
}

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------
void parse(const json& j, SystemConfig& c) {
    read(j, "log_level",         c.log_level);
    read(j, "log_file",          c.log_file);
    read(j, "inference_threads", c.inference_threads);
    read(j, "inference_workers", c.inference_workers);
    read(j, "metrics_port",      c.metrics_port);
    read(j, "stats_interval_s",  c.stats_interval_s);
}

void parse(const json& j, MotionGateConfig& c) {
    read(j, "enabled",                  c.enabled);
    read(j, "width",                    c.width);
    read(j, "height",                   c.height);
    read(j, "pixel_threshold",          c.pixel_threshold);
    read(j, "min_area_fraction",        c.min_area_fraction);
    read(j, "forced_interval_s",        c.forced_interval_s);
    read(j, "background_learning_rate", c.background_learning_rate);
}

void parse(const json& j, DetectorConfig& c) {
    read(j, "model_path",              c.model_path);
    read(j, "input_size",              c.input_size);
    read(j, "confidence_threshold",    c.confidence_threshold);
    read(j, "nms_iou_threshold",       c.nms_iou_threshold);
    read(j, "min_box_height_fraction", c.min_box_height_fraction);
    read(j, "classes_of_interest",     c.classes_of_interest);
    read(j, "max_detections",          c.max_detections);
}

void parse(const json& j, PoseConfig& c) {
    read(j, "enabled",              c.enabled);
    read(j, "model_path",           c.model_path);
    read(j, "input_size",           c.input_size);
    read(j, "keypoint_threshold",   c.keypoint_threshold);
    read(j, "min_people_in_frame",  c.min_people_in_frame);
    read(j, "trigger_proximity_m",  c.trigger_proximity_m);
    read(j, "min_person_height_px", c.min_person_height_px);
}

void parse(const json& j, TrackerConfig& c) {
    read(j, "iou_match_threshold", c.iou_match_threshold);
    read(j, "max_age_frames",      c.max_age_frames);
    read(j, "min_hits",            c.min_hits);
    read(j, "process_noise",       c.process_noise);
    read(j, "measurement_noise",   c.measurement_noise);
}

void parse(const json& j, GroundPlaneConfig& c) {
    read(j, "enabled",                 c.enabled);
    read(j, "max_valid_distance_m",    c.max_valid_distance_m);
    read(j, "assumed_person_height_m", c.assumed_person_height_m);

    if (j.contains("correspondences")) {
        c.correspondences.clear();
        for (const auto& pair : j.at("correspondences")) {
            GroundPointPair p;
            if (!pair.contains("image") || !pair.contains("world")) {
                throw std::runtime_error{
                    "each ground_plane correspondence needs 'image' [x,y] and "
                    "'world' [x,y]"};
            }
            const auto& img = pair.at("image");
            const auto& wld = pair.at("world");
            if (img.size() != 2 || wld.size() != 2) {
                throw std::runtime_error{
                    "ground_plane correspondence points must be [x, y]"};
            }
            p.image.x = img[0].get<float>();
            p.image.y = img[1].get<float>();
            p.world.x = wld[0].get<double>();
            p.world.y = wld[1].get<double>();
            c.correspondences.push_back(p);
        }
    }
}

void parse(const json& j, ZoneConfig& c) {
    read(j, "name",              c.name);
    read(j, "active_from_hour",  c.active_from_hour);
    read(j, "active_to_hour",    c.active_to_hour);
    read(j, "threat_multiplier", c.threat_multiplier);
    read(j, "alert_on_entry",    c.alert_on_entry);

    if (j.contains("polygon")) {
        c.polygon.clear();
        for (const auto& pt : j.at("polygon")) {
            if (pt.size() != 2) {
                throw std::runtime_error{"zone polygon points must be [x, y]"};
            }
            c.polygon.push_back(PixelPoint{pt[0].get<float>(), pt[1].get<float>()});
        }
    }
}

void parse(const json& j, RulesConfig& c) {
    read(j, "running_enabled",           c.running_enabled);
    read(j, "running_speed_mps",         c.running_speed_mps);
    read(j, "running_sustain_s",         c.running_sustain_s);

    read(j, "approach_enabled",             c.approach_enabled);
    read(j, "approach_closing_speed_mps",   c.approach_closing_speed_mps);
    read(j, "approach_trigger_distance_m",  c.approach_trigger_distance_m);
    read(j, "approach_min_closing_m",       c.approach_min_closing_m);
    read(j, "approach_max_closing_mps",     c.approach_max_closing_mps);
    read(j, "approach_min_track_age_s",     c.approach_min_track_age_s);

    read(j, "fall_enabled",             c.fall_enabled);
    read(j, "fall_drop_m",              c.fall_drop_m);
    read(j, "fall_window_s",            c.fall_window_s);
    read(j, "fall_stillness_s",         c.fall_stillness_s);
    read(j, "fall_stillness_speed_mps", c.fall_stillness_speed_mps);

    read(j, "loiter_enabled",    c.loiter_enabled);
    read(j, "loiter_radius_m",   c.loiter_radius_m);
    read(j, "loiter_duration_s", c.loiter_duration_s);

    read(j, "crowd_enabled",    c.crowd_enabled);
    read(j, "crowd_min_people", c.crowd_min_people);
    read(j, "crowd_radius_m",   c.crowd_radius_m);
    read(j, "crowd_window_s",        c.crowd_window_s);
    read(j, "crowd_convergence_mps", c.crowd_convergence_mps);
    read(j, "crowd_min_shrink_m",    c.crowd_min_shrink_m);

    read(j, "erratic_enabled",       c.erratic_enabled);
    read(j, "erratic_limb_speed_mps", c.erratic_limb_speed_mps);
    read(j, "erratic_window_s",      c.erratic_window_s);
    read(j, "erratic_min_reversals", c.erratic_min_reversals);

    read(j, "tailgate_enabled",    c.tailgate_enabled);
    read(j, "tailgate_distance_m", c.tailgate_distance_m);
    read(j, "tailgate_duration_s", c.tailgate_duration_s);

    read(j, "velocity_smoothing_alpha", c.velocity_smoothing_alpha);
    read(j, "history_window_s",         c.history_window_s);
}

void parse(const json& j, AudioConfig& c) {
    read(j, "enabled",          c.enabled);
    read(j, "sample_rate",      c.sample_rate);
    read(j, "frame_size",       c.frame_size);
    read(j, "hop_size",         c.hop_size);
    read(j, "n_mels",           c.n_mels);
    read(j, "context_frames",   c.context_frames);
    read(j, "model_path",       c.model_path);
    read(j, "scream_threshold", c.scream_threshold);
    read(j, "glass_threshold",  c.glass_threshold);
    read(j, "impact_threshold", c.impact_threshold);
    read(j, "noise_floor_dbfs", c.noise_floor_dbfs);
    read(j, "refractory_s",     c.refractory_s);
}

void parse(const json& j, FusionConfig& c) {
    read(j, "signal_weights",       c.signal_weights);
    read(j, "evidence_window_s",    c.evidence_window_s);
    read(j, "evidence_half_life_s", c.evidence_half_life_s);

    read(j, "night_multiplier", c.night_multiplier);
    read(j, "night_from_hour",  c.night_from_hour);
    read(j, "night_to_hour",    c.night_to_hour);

    read(j, "isolation_multiplier",   c.isolation_multiplier);
    read(j, "isolation_max_people",   c.isolation_max_people);
    read(j, "crowd_damping",          c.crowd_damping);
    read(j, "crowd_damping_min_people", c.crowd_damping_min_people);

    read(j, "raise_threshold",  c.raise_threshold);
    read(j, "clear_threshold",  c.clear_threshold);
    read(j, "raise_sustain_s",  c.raise_sustain_s);
    read(j, "cooldown_s",       c.cooldown_s);

    read(j, "severity_medium_at",   c.severity_medium_at);
    read(j, "severity_high_at",     c.severity_high_at);
    read(j, "severity_critical_at", c.severity_critical_at);
}

void parse(const json& j, AlertConfig& c) {
    read(j, "console_enabled",     c.console_enabled);
    read(j, "telegram_enabled",    c.telegram_enabled);
    read(j, "telegram_bot_token",  c.telegram_bot_token);
    read(j, "telegram_chat_id",    c.telegram_chat_id);
    read(j, "clips_enabled",       c.clips_enabled);
    read(j, "clip_directory",      c.clip_directory);
    read(j, "preroll_s",           c.preroll_s);
    read(j, "postroll_s",          c.postroll_s);
    read(j, "max_clip_storage_gb", c.max_clip_storage_gb);
    read(j, "webhook_url",         c.webhook_url);

    if (j.contains("min_severity")) {
        c.min_severity = severity_from_string(j.at("min_severity").get<std::string>());
    }

    // Secrets may come from the environment instead of the file, so a token
    // never has to be written to disk. Environment wins if both are present.
    if (const char* tok = std::getenv("ARGUS_TELEGRAM_TOKEN")) {
        c.telegram_bot_token = tok;
    }
    if (const char* chat = std::getenv("ARGUS_TELEGRAM_CHAT_ID")) {
        c.telegram_chat_id = chat;
    }
}

void parse(const json& j, StreamConfig& c) {
    read(j, "id",                c.id);
    read(j, "name",              c.name);
    read(j, "url",               c.url);
    read(j, "enabled",           c.enabled);
    read(j, "target_fps",        c.target_fps);
    read(j, "analysis_width",    c.analysis_width);
    read(j, "reconnect_delay_s", c.reconnect_delay_s);
    read(j, "audio_enabled",     c.audio_enabled);
    read(j, "realtime_file_playback", c.realtime_file_playback);

    if (j.contains("ground_plane")) {
        parse(j.at("ground_plane"), c.ground_plane);
    }
    if (j.contains("zones")) {
        c.zones.clear();
        for (const auto& z : j.at("zones")) {
            ZoneConfig zone;
            parse(z, zone);
            c.zones.push_back(std::move(zone));
        }
    }
}

// ---------------------------------------------------------------------------
// Serialisation
// ---------------------------------------------------------------------------
json dump(const SystemConfig& c) {
    return json{{"log_level", c.log_level},
                {"log_file", c.log_file},
                {"inference_threads", c.inference_threads},
                {"inference_workers", c.inference_workers},
                {"metrics_port", c.metrics_port},
                {"stats_interval_s", c.stats_interval_s}};
}

json dump(const MotionGateConfig& c) {
    return json{{"enabled", c.enabled},
                {"width", c.width},
                {"height", c.height},
                {"pixel_threshold", c.pixel_threshold},
                {"min_area_fraction", c.min_area_fraction},
                {"forced_interval_s", c.forced_interval_s},
                {"background_learning_rate", c.background_learning_rate}};
}

json dump(const DetectorConfig& c) {
    return json{{"model_path", c.model_path},
                {"input_size", c.input_size},
                {"confidence_threshold", c.confidence_threshold},
                {"nms_iou_threshold", c.nms_iou_threshold},
                {"min_box_height_fraction", c.min_box_height_fraction},
                {"classes_of_interest", c.classes_of_interest},
                {"max_detections", c.max_detections}};
}

json dump(const PoseConfig& c) {
    return json{{"enabled", c.enabled},
                {"model_path", c.model_path},
                {"input_size", c.input_size},
                {"keypoint_threshold", c.keypoint_threshold},
                {"min_people_in_frame", c.min_people_in_frame},
                {"trigger_proximity_m", c.trigger_proximity_m},
                {"min_person_height_px", c.min_person_height_px}};
}

json dump(const TrackerConfig& c) {
    return json{{"iou_match_threshold", c.iou_match_threshold},
                {"max_age_frames", c.max_age_frames},
                {"min_hits", c.min_hits},
                {"process_noise", c.process_noise},
                {"measurement_noise", c.measurement_noise}};
}

json dump(const GroundPlaneConfig& c) {
    json corr = json::array();
    for (const auto& p : c.correspondences) {
        corr.push_back(json{{"image", {p.image.x, p.image.y}},
                            {"world", {p.world.x, p.world.y}}});
    }
    return json{{"enabled", c.enabled},
                {"correspondences", corr},
                {"max_valid_distance_m", c.max_valid_distance_m},
                {"assumed_person_height_m", c.assumed_person_height_m}};
}

json dump(const ZoneConfig& c) {
    json poly = json::array();
    for (const auto& p : c.polygon) {
        poly.push_back({p.x, p.y});
    }
    return json{{"name", c.name},
                {"polygon", poly},
                {"active_from_hour", c.active_from_hour},
                {"active_to_hour", c.active_to_hour},
                {"threat_multiplier", c.threat_multiplier},
                {"alert_on_entry", c.alert_on_entry}};
}

json dump(const RulesConfig& c) {
    return json{{"running_enabled", c.running_enabled},
                {"running_speed_mps", c.running_speed_mps},
                {"running_sustain_s", c.running_sustain_s},
                {"approach_enabled", c.approach_enabled},
                {"approach_closing_speed_mps", c.approach_closing_speed_mps},
                {"approach_trigger_distance_m", c.approach_trigger_distance_m},
                {"approach_min_closing_m", c.approach_min_closing_m},
                {"approach_max_closing_mps", c.approach_max_closing_mps},
                {"approach_min_track_age_s", c.approach_min_track_age_s},
                {"fall_enabled", c.fall_enabled},
                {"fall_drop_m", c.fall_drop_m},
                {"fall_window_s", c.fall_window_s},
                {"fall_stillness_s", c.fall_stillness_s},
                {"fall_stillness_speed_mps", c.fall_stillness_speed_mps},
                {"loiter_enabled", c.loiter_enabled},
                {"loiter_radius_m", c.loiter_radius_m},
                {"loiter_duration_s", c.loiter_duration_s},
                {"crowd_enabled", c.crowd_enabled},
                {"crowd_min_people", c.crowd_min_people},
                {"crowd_radius_m", c.crowd_radius_m},
                {"crowd_window_s", c.crowd_window_s},
                {"crowd_convergence_mps", c.crowd_convergence_mps},
                {"crowd_min_shrink_m", c.crowd_min_shrink_m},
                {"erratic_enabled", c.erratic_enabled},
                {"erratic_limb_speed_mps", c.erratic_limb_speed_mps},
                {"erratic_window_s", c.erratic_window_s},
                {"erratic_min_reversals", c.erratic_min_reversals},
                {"tailgate_enabled", c.tailgate_enabled},
                {"tailgate_distance_m", c.tailgate_distance_m},
                {"tailgate_duration_s", c.tailgate_duration_s},
                {"velocity_smoothing_alpha", c.velocity_smoothing_alpha},
                {"history_window_s", c.history_window_s}};
}

json dump(const AudioConfig& c) {
    return json{{"enabled", c.enabled},
                {"sample_rate", c.sample_rate},
                {"frame_size", c.frame_size},
                {"hop_size", c.hop_size},
                {"n_mels", c.n_mels},
                {"context_frames", c.context_frames},
                {"model_path", c.model_path},
                {"scream_threshold", c.scream_threshold},
                {"glass_threshold", c.glass_threshold},
                {"impact_threshold", c.impact_threshold},
                {"noise_floor_dbfs", c.noise_floor_dbfs},
                {"refractory_s", c.refractory_s}};
}

json dump(const FusionConfig& c) {
    return json{{"signal_weights", c.signal_weights},
                {"evidence_window_s", c.evidence_window_s},
                {"evidence_half_life_s", c.evidence_half_life_s},
                {"night_multiplier", c.night_multiplier},
                {"night_from_hour", c.night_from_hour},
                {"night_to_hour", c.night_to_hour},
                {"isolation_multiplier", c.isolation_multiplier},
                {"isolation_max_people", c.isolation_max_people},
                {"crowd_damping", c.crowd_damping},
                {"crowd_damping_min_people", c.crowd_damping_min_people},
                {"raise_threshold", c.raise_threshold},
                {"clear_threshold", c.clear_threshold},
                {"raise_sustain_s", c.raise_sustain_s},
                {"cooldown_s", c.cooldown_s},
                {"severity_medium_at", c.severity_medium_at},
                {"severity_high_at", c.severity_high_at},
                {"severity_critical_at", c.severity_critical_at}};
}

json dump(const AlertConfig& c) {
    return json{{"console_enabled", c.console_enabled},
                {"telegram_enabled", c.telegram_enabled},
                // Deliberately NOT dumping the bot token: --dump-config output
                // gets pasted into issues and chat logs.
                {"telegram_bot_token", c.telegram_bot_token.empty() ? "" : "***"},
                {"telegram_chat_id", c.telegram_chat_id},
                {"clips_enabled", c.clips_enabled},
                {"clip_directory", c.clip_directory},
                {"preroll_s", c.preroll_s},
                {"postroll_s", c.postroll_s},
                {"max_clip_storage_gb", c.max_clip_storage_gb},
                {"min_severity", severity_to_string(c.min_severity)},
                {"webhook_url", c.webhook_url}};
}

json dump(const StreamConfig& c) {
    json zones = json::array();
    for (const auto& z : c.zones) {
        zones.push_back(dump(z));
    }
    return json{{"id", c.id},
                {"name", c.name},
                {"url", c.url},
                {"enabled", c.enabled},
                {"target_fps", c.target_fps},
                {"analysis_width", c.analysis_width},
                {"reconnect_delay_s", c.reconnect_delay_s},
                {"audio_enabled", c.audio_enabled},
                {"realtime_file_playback", c.realtime_file_playback},
                {"ground_plane", dump(c.ground_plane)},
                {"zones", zones}};
}

}  // namespace

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
Config Config::from_json_string(const std::string& text) {
    Config cfg;

    json j;
    try {
        j = json::parse(text, /*cb=*/nullptr, /*allow_exceptions=*/true,
                        /*ignore_comments=*/true);
    } catch (const json::parse_error& e) {
        throw std::runtime_error{std::string{"config is not valid JSON: "} + e.what()};
    }

    if (j.contains("system"))   parse(j.at("system"),   cfg.system);
    if (j.contains("motion"))   parse(j.at("motion"),   cfg.motion);
    if (j.contains("detector")) parse(j.at("detector"), cfg.detector);
    if (j.contains("pose"))     parse(j.at("pose"),     cfg.pose);
    if (j.contains("tracker"))  parse(j.at("tracker"),  cfg.tracker);
    if (j.contains("rules"))    parse(j.at("rules"),    cfg.rules);
    if (j.contains("audio"))    parse(j.at("audio"),    cfg.audio);
    if (j.contains("fusion"))   parse(j.at("fusion"),   cfg.fusion);
    if (j.contains("alert"))    parse(j.at("alert"),    cfg.alert);

    if (j.contains("streams")) {
        StreamId next_id = 0;
        for (const auto& s : j.at("streams")) {
            StreamConfig sc;
            sc.id = next_id;  // overridden if the file specifies one
            parse(s, sc);
            next_id = sc.id + 1;
            cfg.streams.push_back(std::move(sc));
        }
    }

    return cfg;
}

Config Config::load(const std::string& path) {
    std::ifstream in{path};
    if (!in) {
        throw std::runtime_error{"cannot open config file: " + path};
    }
    std::ostringstream buf;
    buf << in.rdbuf();

    Config cfg = from_json_string(buf.str());

    LOG_INFO("config", "loaded " << path << " with " << cfg.streams.size()
                                 << " stream(s)");
    return cfg;
}

std::string Config::to_json_string(int indent) const {
    json streams_json = json::array();
    for (const auto& s : streams) {
        streams_json.push_back(dump(s));
    }

    const json j{{"system", dump(system)},
                 {"motion", dump(motion)},
                 {"detector", dump(detector)},
                 {"pose", dump(pose)},
                 {"tracker", dump(tracker)},
                 {"rules", dump(rules)},
                 {"audio", dump(audio)},
                 {"fusion", dump(fusion)},
                 {"alert", dump(alert)},
                 {"streams", streams_json}};

    return j.dump(indent);
}

void Config::save(const std::string& path) const {
    std::ofstream out{path};
    if (!out) {
        throw std::runtime_error{"cannot write config file: " + path};
    }
    out << to_json_string() << '\n';
}

std::vector<std::string> Config::validate() const {
    std::vector<std::string> problems;
    auto err = [&problems](std::string m) { problems.push_back(std::move(m)); };

    // --- Streams -----------------------------------------------------------
    if (streams.empty()) {
        err("no streams configured — Argus has nothing to watch");
    }

    std::vector<StreamId> ids;
    for (const auto& s : streams) {
        if (s.url.empty() && s.enabled) {
            err("stream '" + s.name + "' is enabled but has no url");
        }
        if (s.target_fps <= 0 || s.target_fps > 60) {
            err("stream '" + s.name + "': target_fps must be 1..60");
        }
        if (std::find(ids.begin(), ids.end(), s.id) != ids.end()) {
            err("duplicate stream id " + std::to_string(s.id));
        }
        ids.push_back(s.id);

        if (s.ground_plane.enabled && s.ground_plane.correspondences.size() < 4) {
            err("stream '" + s.name +
                "': ground_plane needs at least 4 correspondences (run "
                "argus_calibrate)");
        }
        for (const auto& z : s.zones) {
            if (z.polygon.size() < 3) {
                err("stream '" + s.name + "' zone '" + z.name +
                    "': a polygon needs at least 3 points");
            }
        }
    }

    // --- Detector ----------------------------------------------------------
    if (detector.input_size % 32 != 0) {
        err("detector.input_size must be a multiple of 32 (got " +
            std::to_string(detector.input_size) + ")");
    }
    if (detector.confidence_threshold < 0.0F || detector.confidence_threshold > 1.0F) {
        err("detector.confidence_threshold must be 0..1");
    }

    // --- Hysteresis --------------------------------------------------------
    // The single most important invariant in the whole config. If the clear
    // threshold is not strictly below the raise threshold there is no deadband,
    // and the alert state will chatter — the exact failure hysteresis exists to
    // prevent.
    if (fusion.clear_threshold >= fusion.raise_threshold) {
        err("fusion.clear_threshold (" + std::to_string(fusion.clear_threshold) +
            ") must be strictly below fusion.raise_threshold (" +
            std::to_string(fusion.raise_threshold) +
            ") or alerts will flicker");
    }

    if (!(fusion.severity_medium_at <= fusion.severity_high_at &&
          fusion.severity_high_at <= fusion.severity_critical_at)) {
        err("fusion severity bands must satisfy medium <= high <= critical");
    }

    // --- Audio -------------------------------------------------------------
    if (audio.enabled) {
        if (audio.hop_size > audio.frame_size) {
            err("audio.hop_size must not exceed audio.frame_size");
        }
        if ((audio.frame_size & (audio.frame_size - 1)) != 0) {
            err("audio.frame_size must be a power of two (FFT requirement), got " +
                std::to_string(audio.frame_size));
        }
    }

    // --- System ------------------------------------------------------------
    if (system.inference_workers < 1) {
        err("system.inference_workers must be at least 1");
    }
    if (system.inference_threads < 1) {
        err("system.inference_threads must be at least 1");
    }

    // --- Alerting ----------------------------------------------------------
    if (alert.telegram_enabled &&
        (alert.telegram_bot_token.empty() || alert.telegram_chat_id.empty())) {
        err("alert.telegram_enabled is true but the token or chat id is missing "
            "(set ARGUS_TELEGRAM_TOKEN and ARGUS_TELEGRAM_CHAT_ID)");
    }
    if (alert.preroll_s < 0.0 || alert.preroll_s > 60.0) {
        err("alert.preroll_s must be 0..60");
    }

    return problems;
}

}  // namespace argus
