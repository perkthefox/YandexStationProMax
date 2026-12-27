#pragma once

#include "assistant/assistant_intents.hpp"
#include "assistant/quick_commands.hpp"
#include "assistant/wake_recovery_policy.hpp"

#include <functional>
#include <string>

namespace openstation {

// Only a stand-alone dismissal can take precedence over a spoken reply.
// Leave music-specific requests, quoted text and future schedules to their
// existing routers. Keep digits for this check, unlike the wake-word tokenizer.
inline bool short_alarm_stop(const std::string& raw, const std::string& names) {
    if (raw.find('?') != std::string::npos) return false;
    const auto wake = recovery_wake_prefix(raw, names);
    const auto text = detail::direct_request(raw, wake);
    return detail::intent_in(text, {"стоп", "хватит", "замолчи", "отбой", "stop"});
}

// A ringing signal owns this command, even when a reply or its playback tail
// overlaps it. Clear the reply first so stopping the session cannot discard
// the acknowledgement chime. Never send a generic player command here.
template<class EndReply>
bool dispatch_ringing_stop(bool ringing, const std::function<void(const QuickAction&)>& quick,
                           EndReply end_reply) {
    if (!ringing) return false;
    if (quick) {
        end_reply();
        quick({QuickCommand::AlarmStop, 0, {}});
    }
    return true;
}

} // namespace openstation
