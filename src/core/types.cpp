#include "argus/core/types.hpp"

namespace argus {

const char* to_string(AudioEvent e) noexcept {
    switch (e) {
        case AudioEvent::None:        return "none";
        case AudioEvent::Scream:      return "scream";
        case AudioEvent::GlassBreak:  return "glass_break";
        case AudioEvent::Impact:      return "impact";
        case AudioEvent::RaisedVoice: return "raised_voice";
        case AudioEvent::Count:       return "invalid";
    }
    return "unknown";
}

const char* to_string(ObjectClass c) noexcept {
    switch (c) {
        case ObjectClass::Person:     return "person";
        case ObjectClass::Bicycle:    return "bicycle";
        case ObjectClass::Car:        return "car";
        case ObjectClass::Motorcycle: return "motorcycle";
        case ObjectClass::Bus:        return "bus";
        case ObjectClass::Truck:      return "truck";
        case ObjectClass::Backpack:   return "backpack";
        case ObjectClass::Handbag:    return "handbag";
        case ObjectClass::Suitcase:   return "suitcase";
        case ObjectClass::Knife:      return "knife";
        case ObjectClass::Unknown:    return "unknown";
    }
    return "unknown";
}

const char* to_string(SignalType s) noexcept {
    switch (s) {
        case SignalType::Running:         return "running";
        case SignalType::RapidApproach:   return "rapid_approach";
        case SignalType::Fall:            return "fall";
        case SignalType::Loitering:       return "loitering";
        case SignalType::Crowding:        return "crowding";
        case SignalType::ErraticMotion:   return "erratic_motion";
        case SignalType::ZoneIntrusion:   return "zone_intrusion";
        case SignalType::Tailgating:      return "tailgating";
        case SignalType::AudioScream:     return "audio_scream";
        case SignalType::AudioGlassBreak: return "audio_glass_break";
        case SignalType::AudioImpact:     return "audio_impact";
        case SignalType::Count:           return "invalid";
    }
    return "unknown";
}

const char* to_string(Severity s) noexcept {
    switch (s) {
        case Severity::Info:     return "INFO";
        case Severity::Low:      return "LOW";
        case Severity::Medium:   return "MEDIUM";
        case Severity::High:     return "HIGH";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

}  // namespace argus
