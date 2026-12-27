#pragma once

#include "assistant/assistant_intents.hpp"
#include <string_view>

namespace openstation::dialogue {

// Decide once, on the final model turn. Tool calls, partial transcripts and the
// last reply of the previous turn must never grant a listening window.
enum class FollowUp { End, Question, Conversation, Retry, Greeting };

inline bool starts_with_words(std::string_view text, std::initializer_list<std::string_view> phrases) {
    for (const auto p : phrases) {
        if (text == p || (text.size() > p.size() && text[p.size()] == ' ' && text.substr(0, p.size()) == p))
            return true;
    }
    return false;
}

inline FollowUp decide(std::string_view request, std::string_view reply, std::string_view wake_name = {}) {
    // Don't infer permission to listen from an absent/failed reply.
    const auto end = reply.find_last_not_of(" \r\n\t");
    if (end == std::string_view::npos) return FollowUp::End;
    reply = reply.substr(0, end + 1);

    const auto user = detail::direct_request(request, wake_name);
    if (detail::intent_in(user, {"спасибо", "все спасибо", "на этом все", "до свидания", "пока",
                                 "не слушай", "не продолжай", "thanks", "goodbye"}) ||
        user.find("без продолжения") != std::string::npos ||
        user.find("не слушай меня дальше") != std::string::npos ||
        user.find("дальше не слушай") != std::string::npos ||
        user.find("ответь и выключись") != std::string::npos ||
        user.find("ответь и закончи") != std::string::npos ||
        user.find("не слушай дальше") != std::string::npos ||
        user.find("больше не слушай") != std::string::npos ||
        user.find("без встречных вопросов") != std::string::npos ||
        user.find("не задавай вопросов") != std::string::npos ||
        user.find("не жди ответа") != std::string::npos)
        return FollowUp::End;
    if (starts_with_words(user, {"давай поговорим", "давай поболтаем", "поговори со мной", "давай обсудим",
                                 "давай поиграем", "задавай мне вопросы", "продолжим разговор",
                                 "не отключайся", "продолжай слушать", "подожди моего ответа",
                                 "keep listening", "let us talk"}))
        return FollowUp::Conversation;

    // The assistant signals that it needs a response with its final question.
    // Ignore questions earlier in an explanation, quoted speech, and generic
    // offers appended to an otherwise complete answer.
    const bool question = reply.back() == '?';
    const auto body = reply.find_last_not_of(".!? \r\n\t");
    if (body == std::string_view::npos) return FollowUp::End;
    reply = reply.substr(0, body + 1);
    const auto boundary = reply.find_last_of(".!?\n");
    if (boundary != std::string_view::npos) reply.remove_prefix(boundary + 1);
    const auto last = detail::normalize_intent_text(reply);
    if (last.empty()) return FollowUp::End;
    if (starts_with_words(last, {"чем еще могу помочь", "что нибудь еще", "еще что нибудь",
                                 "еще вопросы", "остались вопросы", "хочешь узнать больше",
                                 "рассказать еще", "хочешь расскажу", "anything else",
                                 "is there anything else"}))
        return FollowUp::End;
    if (question) return FollowUp::Question;
    // ASR/TTS sometimes omits terminal punctuation on requests for input.
    if (starts_with_words(last, {"уточни", "уточните", "повтори пожалуйста", "повторите пожалуйста",
                                 "назови время", "назовите время", "please clarify", "please repeat"}) ||
        detail::intent_in(last, {"слушаю", "я слушаю", "да слушаю", "твой ход", "ваш ход"}))
        return FollowUp::Question;
    return FollowUp::End;
}

inline bool listen(FollowUp decision, int seconds, bool stop, bool voice) {
    return seconds > 0 && !stop && (voice || decision == FollowUp::Greeting) && decision != FollowUp::End;
}

} // namespace openstation::dialogue
