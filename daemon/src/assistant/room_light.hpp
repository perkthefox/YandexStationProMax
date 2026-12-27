#pragma once

#include "assistant/native_home.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include <optional>
#include <string_view>

namespace openstation::native_home {

// Use the same signed-in speaker and the same room-relative target as the
// stock voice flow. Never fan out a command to a list of household devices.
enum class LightResult { Confirmed, Unconfirmed, Unavailable };

// Only an imperative addressed to this room. Keep quoted commands, named
// rooms, durations, brightness levels and multi-action requests with GPT.
inline std::optional<bool> room_light_intent(const std::string& raw, const std::string& names) {
    if (raw.empty() || raw.size() > 200) return {};
    for (unsigned char c : raw) {
        if (c < 128 && std::string_view(" \t\n\r,.!").find(c) == std::string_view::npos) return {};
    }
    for (const char* quote : {"«","»","“","”","„","‘","’"})
        if (raw.find(quote) != std::string::npos) return {};
    SentencePieceTokenizer tokenizer;
    auto text = tokenizer.normalize_spoken_phrase(raw);
    const auto name = recovery_wake_prefix(text, names);
    if (!name.empty()) text.erase(0, name.size() + 1);
    const std::string prefix = "пожалуйста ", suffix = " пожалуйста";
    if (text.rfind(prefix,0) == 0) text.erase(0, prefix.size());
    if (text.size() > suffix.size() && text.compare(text.size()-suffix.size(),suffix.size(),suffix) == 0)
        text.resize(text.size()-suffix.size());
    if (text == "включи свет") return true;
    if (text == "выключи свет") return false;
    return {};
}

template<class Invoke>
LightResult room_light(bool on, Invoke invoke) {
    auto request = Value::make_obj();
    request["target"] = Value::make_str("свет в этой комнате");
    request["kind"] = Value::make_str(on ? "on" : "off");
    const auto confirmed = [&](const Value& result) {
        Reading r;
        return parse_reading(str_field(result, "state"), r) && r.on == on && !r.room.empty();
    };
    const auto initial = invoke(request);
    if (!initial.is_obj()) return LightResult::Unavailable;
    if (confirmed(initial)) return LightResult::Confirmed;
    // The state reported directly after a successful switch can still be
    // stale. Only repeat the question, never the action.
    request["kind"] = Value::make_str("read");
    return confirmed(invoke(request)) ? LightResult::Confirmed : LightResult::Unconfirmed;
}

} // namespace openstation::native_home
