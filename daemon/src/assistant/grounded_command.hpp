#pragma once

#include "assistant/compound_command.hpp"
#include "assistant/room_light.hpp"
#include "assistant/short_music_command.hpp"
#include "assistant/volume_command.hpp"
#include "utils/text.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace openstation::live_v3 {

inline constexpr char kLocalTool[] = "station_local_command";
enum class GroundedTarget { Music, Volume, AlarmVolume, RoomLight };
struct GroundedCommand {
    GroundedTarget target;
    ShortMusicCommand music = ShortMusicCommand::None;
    VolumeCommand volume{};
    bool light_on = false;
};

// Do this on the whole phrase. A custom KWS alias can itself match "не"
// or "если", which must not turn a negation into permission to act.
inline bool conditional_or_negative(const std::string& raw) {
    const auto words = " " + normalize_volume_phrase(raw) + " ";
    return words.find(" если ") != words.npos || words.find(" не ") != words.npos;
}

// Validate before the speech tokenizer drops quotes, signed quantities,
// unsupported letters, question marks, and other context.
inline bool plain_command(const std::string& raw) {
    if (raw.empty() || raw.size() > 200 || !utf8_is_valid(raw) || raw.find("..") != raw.npos) return false;
    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = raw[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            std::string_view(" ,.!%").find(c) != std::string_view::npos) continue;
        if (c != 0xd0 && c != 0xd1) return false;
        const unsigned char next = raw[++i]; // valid two-byte UTF-8
        if (c == 0xd0 ? (next < 0x90 && next != 0x81) : (next > 0x8f && next != 0x91)) return false;
    }
    return true;
}

// Input must be the *whole final* turn.done transcript, never a delta,
// tool argument, assistant text or a phrase extracted from a longer request.
inline std::optional<GroundedCommand> grounded_command(const std::string& final,
        const std::string& names, int step = kVoiceVolumeStep) {
    if (!plain_command(final) || conditional_or_negative(final)) return {};
    // Keep a wake-name boundary and customary commas around "пожалуйста".
    // Never combine two clauses ("громкость двадцать. Пять") into a number.
    auto clause = ascii_and_ru_lower(final);
    clause.erase(clause.find_last_not_of(" .!") + 1);
    for (auto i = clause.find_first_of(",.!"); i != clause.npos; i = clause.find_first_of(",.!", i+1)) {
        if (wake_address_only(clause.substr(0, i), names)) { clause.erase(0, i + 1); break; }
    }
    if (clause.empty() || clause.back() == ',' || clause.find_first_of(".!") != clause.npos) return {};
    constexpr std::string_view please = "пожалуйста";
    for (auto i = clause.find(','); i != clause.npos; i = clause.find(',', i+1)) {
        const auto next = clause.find_first_not_of(' ', i+1);
        const bool after = i >= please.size() && clause.compare(i-please.size(), please.size(), please) == 0;
        if (!after && (next == clause.npos || clause.compare(next, please.size(), please))) return {};
        clause[i] = ' ';
    }
    if (compound_command(clause)) return {};
    auto words = normalize_volume_phrase(final);
    const auto name = recovery_wake_prefix(words, names);
    if (!name.empty()) {
        // KWS drops digits. Do not lose one inside or before an address.
        if (words.compare(0, name.size(), name) || words.size() <= name.size() || words[name.size()] != ' ')
            return {};
        words.erase(0, name.size() + 1);
    }
    if (words.rfind("а ", 0) == 0) return {};

    const bool alarm = mentions_alarm_volume(words);
    const auto volume = alarm
        ? parse_alarm_volume_command(words, "") : parse_volume_command(words, "", step);
    if (volume.operation == VolumeOperation::Absolute || volume.operation == VolumeOperation::Relative) {
        if (volume.operation == VolumeOperation::Relative && !volume.amount) return {};
        if (words.find("гром") == words.npos && words.find("тише") == words.npos &&
            words.find("звук") == words.npos && words.find("музык") == words.npos) return {};
        return GroundedCommand{alarm ? GroundedTarget::AlarmVolume : GroundedTarget::Volume,
                               ShortMusicCommand::None, volume};
    }
    if (volume.operation != VolumeOperation::None || has_short_command_qualifier(final)) return {};

    auto music = short_music_command(words, "");
    if (words == "назад" || words == "назад пожалуйста" || words == "пожалуйста назад")
        music = ShortMusicCommand::Prev;
    if (music != ShortMusicCommand::None) return GroundedCommand{GroundedTarget::Music, music};

    // Only the literal local suffix may qualify a room-relative command.
    const std::string local = " в этой комнате";
    const auto at = words.find(local);
    if (at != words.npos && (words.size() == at + local.size() || words.substr(at + local.size()) == " пожалуйста"))
        words.erase(at, local.size());
    if (auto on = native_home::room_light_intent(words, ""))
        return GroundedCommand{GroundedTarget::RoomLight, ShortMusicCommand::None, {}, *on};
    return {};
}

// One instance per explicitly actionable, context-free voice request.
// Drive exclusively from the session worker. Never reset on a socket retry.
template<class Command, std::optional<Command>(*resolve)(const std::string&,const std::string&,int)>
class FinalCommandGate {
public:
    enum class Offer { Pending, Duplicate, Refused };
    struct Decision { int id; std::optional<Command> command; };
    static constexpr int64_t settle_ms = 480;
    static constexpr int64_t wait_ms = 3000;

    Offer request(int id, const json::Value& args, int64_t now) {
        if (id <= 0 || id > 64) return Offer::Refused;
        if (id == id_) {
            if (!args.is_obj() || !args.obj_val.empty()) cancel();
            return Offer::Duplicate;
        }
        if (id_) {
            if (!consumed_) cancel();
            return Offer::Refused;
        }
        id_ = id;
        requested_ = now;
        if (!args.is_obj() || !args.obj_val.empty()) cancel();
        return Offer::Pending;
    }

    // The bridge emits user_final followed by turn_end:user. A missing,
    // malformed or oversized transcript can leave only the second event.
    // Once a substantive final exists, even a new delta invalidates it.
    void input() {
        if (finished_ || awaiting_end_) cancel();
    }

    void final(const std::string& text, const std::string& names, int64_t now, int step = kVoiceVolumeStep) {
        if (blocked_) return;
        if (consumed_ || finished_ || awaiting_end_ || text.empty() || text.size()>8192 || !utf8_is_valid(text) ||
            conditional_or_negative(text)) { cancel(); return; }
        awaiting_end_ = true;
        if (plain_command(text) && wake_address_only(text, names)) return;
        finished_ = now;
        proposal_ = resolve(text, names, step);
        if (!proposal_) cancel();
    }

    void user_end() {
        if (!awaiting_end_) cancel();
        awaiting_end_ = false;
    }

    bool pending() const { return id_>0 && !consumed_; }
    bool blocked() const { return blocked_; }
    bool has_final() const { return finished_.has_value(); }
    void cancel() { blocked_ = true; proposal_.reset(); }

    // Empty outer optional means no receipt due. A decision without a command
    // means deny this tool call. Consumption always precedes any side effect.
    std::optional<Decision> take_due(int64_t now, bool input_settled, bool cancelled = false) {
        if (cancelled) cancel();
        if (!id_ || consumed_) return {};
        if (now < requested_ || now - requested_ >= wait_ms ||
            (finished_ && (now < *finished_ || now - *finished_ >= wait_ms))) cancel();
        if (!blocked_ && (awaiting_end_ || !finished_ || !input_settled || now - *finished_ < settle_ms)) return {};
        consumed_ = true;
        return Decision{id_, proposal_};
    }

private:
    int id_ = 0;
    int64_t requested_ = 0;
    std::optional<int64_t> finished_;
    std::optional<Command> proposal_;
    bool blocked_ = false, consumed_ = false, awaiting_end_ = false;
};

using GroundedGate=FinalCommandGate<GroundedCommand,grounded_command>;
} // namespace openstation::live_v3
