#pragma once

#include "assistant/grounded_command.hpp"
#include "assistant/live_alarms.hpp"
#include "assistant/live_apps.hpp"
#include <variant>

namespace openstation::live_v3 {

// Never deserialize an action, target or argument from an LLM. The single
// tool exposed to the voice backend accepts an empty object, and the host
// constructs a typed plan from the entire final user utterance.
struct PlayMusic { bool wave; };
using Action = std::variant<GroundedCommand, AlarmCommand, AppCommand, PlayMusic>;

inline std::optional<Action> station_action(const std::string& final, const std::string& names, int step) {
    if (final.empty() || final.size()>768 || !utf8_is_valid(final) ||
        conditional_or_negative(final)) return {};
    std::optional<Action> found;
    if (auto local=grounded_command(final,names,step)) found=*local;
    if (auto alarm=alarm_command(final,names)) {
        if (found) return {};
        found=*alarm;
    }
    if (auto app=app_command(final,names)) {
        if (found) return {};
        found=*app;
    }
    if (!found && plain_command(final) && !has_short_command_qualifier(final)) {
        auto words=normalize_volume_phrase(final);
        const auto address=recovery_wake_prefix(words,names);
        if (!address.empty()) words.erase(0,address.size()+1);
        if (words=="включи мою волну" || words=="запусти мою волну") found=PlayMusic{true};
        else if (words=="включи музыку" || words=="запусти музыку") found=PlayMusic{false};
    }
    return found;
}

using ActionGate=FinalCommandGate<Action,station_action>;

// A deferred action retains only scalar identity. Re-check the current
// values at dispatch time, including on the room-light worker.
struct ActionEpoch {
    uint64_t sid, generation, pcm;
    uint32_t interruption;
    int64_t ticket;

    bool current(const ActionEpoch& now, uint64_t voice_sid, uint64_t read_only_sid,
                 int64_t permission_ticket) const {
        return sid && sid == voice_sid && sid != read_only_sid && ticket > 0 && ticket == permission_ticket &&
               sid == now.sid && generation == now.generation && pcm == now.pcm &&
               interruption == now.interruption && ticket == now.ticket;
    }
};

// A stale read-only ticket must never be replaced with a primary ticket.
// The reverse direction would consume a trial armed for the next wake.
template<class TrialTicket, class PrimaryTicket>
inline int64_t claim_permission(uint64_t sid, uint64_t voice_sid, uint64_t read_only_sid,
                                int64_t expected, TrialTicket trial, PrimaryTicket primary) {
    if (!sid || sid != voice_sid || expected <= 0) return 0;
    if (read_only_sid == sid) {
        if (trial(false) != expected || trial(true) != expected) return 0;
    } else if (primary() != expected) return 0;
    return expected;
}

inline json::Value control_tool() {
    using json::Value;
    auto tool=Value::make_obj();
    tool["name"]=Value::make_str(kLocalTool);
    tool["description"]=Value::make_str(
        "Применить одну явную команду пользователя к станции. Только пустой объект. "
        "Станция сама разбирает оригинал фразы. Для громкости, света в этой комнате, "
        "управления музыкой, будильниками и таймерами, открытия приложений и поиска "
        "видео на YouTube. Не повторяй вызов. Сверяй ok, status и частичные результаты.");
    auto schema=Value::make_obj();
    schema["type"]=Value::make_str("object");
    schema["properties"]=Value::make_obj();
    schema["additionalProperties"]=Value::make_bool(false);
    tool["inputSchema"]=std::move(schema);
    return tool;
}

inline json::Value action_status(bool confirmed, const char* failure="unconfirmed") {
    using json::Value;
    auto out=Value::make_obj();
    out["ok"]=Value::make_bool(confirmed);
    out["status"]=Value::make_str(confirmed ? "confirmed" : failure);
    if (!confirmed) out["doNotRetry"]=Value::make_bool(true);
    return out;
}

inline json::Value level_status(const json::Value& reply, bool alarm) {
    using json::Value;
    const auto* ok=reply.get("ok");
    const auto* level=reply.get("volumePercent");
    if (!ok || !ok->is_bool() || !ok->as_bool() || !level || !level->is_num() ||
        level->num_val<0 || level->num_val>100 || level->as_int()!=level->num_val)
        return action_status(false);
    auto result=action_status(true);
    result[alarm ? "alarmVolumePercent" : "volumePercent"]=Value::make_int(level->as_int());
    return result;
}

} // namespace openstation::live_v3
