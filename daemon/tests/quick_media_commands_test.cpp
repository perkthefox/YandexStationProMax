#include "assistant/quick_commands.hpp"
#include "assistant/quiet_speech.hpp"
#include "assistant/voice_stop_policy.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <random>

using namespace openstation;

int main() {
    assert(quick_command_from_transcript(" стоп! ").command == QuickCommand::Stop);
    assert(quick_command_from_transcript("не говори стоп").command == QuickCommand::None);
    assert(quick_command_from_transcript("стоп музыка играет").command == QuickCommand::None);
    using Target = VoiceStopTarget;
    // Reply wins even when music is enabled; a second stop after the reply
    // targets music. A follow-up listening window also targets music.
    assert(voice_stop_target(true, true, true, true, true, true) == Target::Assistant);
    assert(voice_stop_target(false, false, false, true, true, true) == Target::Music);
    assert(voice_stop_target(false, false, true, true, true, true) == Target::Music);
    assert(voice_stop_target(true, false, true, true, true, true) == Target::Assistant);
    assert(voice_stop_target(false, true, false, true, true, true) == Target::Assistant);
    // Disabled interruption cannot fall through to music during a reply.
    assert(voice_stop_target(true, true, true, false, true, true) == Target::Ignore);
    // Shut-up/enough still affect only the assistant, never idle music.
    assert(voice_stop_target(false, false, false, true, true, false) == Target::Ignore);
    assert(voice_stop_target(false, false, true, true, true, false) == Target::Assistant);
    assert(voice_stop_target(false, false, false, true, false, true) == Target::Ignore);
    // A name opens Connecting, then Thinking while its first transcript is pending.
    // Neither state is an answer yet: the following bare stop must reach music.
    assert(voice_stop_target(true, false, true, true, true, true, false, true) == Target::Music);
    assert(voice_stop_target(false, false, true, true, true, true, false, true) == Target::Music);
    // Once real input/response has begun, pending answers still own stop.
    assert(voice_stop_target(true, false, true, true, true, true, false, false) == Target::Assistant);
    // An interrupted answer and audible TTS must never stop underlying music.
    assert(voice_stop_target(false, false, true, true, true, true, true, true) == Target::Assistant);
    assert(voice_stop_target(true, true, true, true, true, true, false, false) == Target::Assistant);
    // The wake chime is feedback, not an answer; no pause after the name is required.
    assert(voice_stop_target(true, true, true, true, true, true, false, true) == Target::Music);
    assert(voice_stop_target(false, false, true, false, true, true, true, true) == Target::Ignore);
    // "Enough/shut up" and disabled music commands cannot become a music stop.
    assert(voice_stop_target(true, false, true, true, true, false, false, true) == Target::Assistant);
    assert(voice_stop_target(true, false, true, true, false, true, false, true) == Target::Assistant);
    assert(quick_command_from_transcript("  на паузу! ").command == QuickCommand::Pause);
    assert(quick_command_from_transcript("сними с паузы").command == QuickCommand::Play);
    assert(quick_command_from_transcript("продолжить").command == QuickCommand::Play);
    assert(quick_command_from_transcript("пожалуйста, возобнови воспроизведение").command == QuickCommand::Play);
    assert(quick_command_from_transcript("включи предыдущую песню").command == QuickCommand::Previous);
    assert(quick_command_from_transcript("переключи трек, пожалуйста!").command == QuickCommand::Next);
    assert(quick_command_from_transcript("музыку на паузу").command == QuickCommand::Pause);
    assert(quick_command_from_transcript("прибавь громкость").command == QuickCommand::Louder);
    assert(quick_command_from_transcript("убавь звук").command == QuickCommand::Quieter);
    for (auto phrase : {"не выключи музыку", "кто сказал выключи музыку", "выключи музыку через час",
                        "сделай музыку тише когда я уйду", "включи радио если будет скучно",
                        "включи радио маяк и выключи лампу", "включи на ютубе не надо",
                        "найди на ютубе    ", "остановим музыку"})
        assert(quick_command_from_transcript(phrase).command == QuickCommand::None);
    assert(quick_command_from_transcript("предыдущий трек").command == QuickCommand::Previous);
    assert(quick_command_from_transcript("следующее видео").command == QuickCommand::VideoNext);
    assert(quick_command_from_transcript("там можно сделать громче музыку").command == QuickCommand::None);
    assert(quick_command_from_transcript("перемотай назад на двадцать секунд").seconds == -20);
    assert(quick_command_from_transcript("перемотай на 30 секунд вперёд").seconds == 30);
    assert(quick_command_from_transcript("перемотай на 20 секунд назад").seconds == -20);
    assert(quick_command_from_transcript("перемотай вперёд 15 секунд").seconds == 15);
    assert(quick_command_from_transcript("перемотай на две минуты вперёд").seconds == 120);
    assert(quick_command_from_transcript("перемотай вперед на секунду").seconds == 1);
    assert(quick_command_from_transcript("перемотай на 601 секунду назад").command == QuickCommand::None);
    assert(quick_command_from_transcript("перемотай на минуту и десять секунд назад").seconds == -70);
    assert(quick_command_from_transcript("прокрути на полторы минуты вперёд").seconds == 90);
    assert(quick_command_from_transcript("перемотай назад на девяносто одну секунду").seconds == -91);
    assert(quick_command_from_transcript("перемотай на десять минут вперёд").seconds == 600);
    for (auto phrase : {"перемотай на минуту", "перемотай назад на 10 минут 1 секунду",
                        "перемотай назад минуту две минуты", "перемотай на 5 секунд назад и стоп"})
        assert(quick_command_from_transcript(phrase).command == QuickCommand::None);
    assert(quick_command_from_transcript("перемотай назад на 2мин 30сек").seconds == -150);
    assert(quick_command_from_transcript("перемотай вперёд на минуту с половиной").seconds == 90);
    assert(quick_command_from_transcript("перемотай назад на 9,5мин 30сек").seconds == -600);
    assert(quick_command_from_transcript("перемотай назад на 9,5мин 31сек").command == QuickCommand::None);
    assert(quick_duration_seconds("1 секунда", 0) == 0);
    assert(quick_duration_seconds("35791394,5 мин", 2147483647) == 0);
    assert(quick_command_from_transcript("перемотай на много секунд назад").command == QuickCommand::None);
    assert(quick_command_from_transcript("включи на ютубе").command == QuickCommand::None);
    const auto search = quick_command_from_transcript("найди на ютубе северное сияние");
    assert(search.command == QuickCommand::YouTubeSearch && search.query == "северное сияние");
    assert(quick_command_from_transcript("найди на ютуби джаз").query == "джаз");
    const auto suffix = quick_command_from_transcript("найди северное сияние на ютубе");
    assert(suffix.command == QuickCommand::YouTubeSearch && suffix.query == "северное сияние");
    const auto yt_radio = quick_command_from_transcript("включи радио маяк на youtube");
    assert(yt_radio.command == QuickCommand::YouTube && yt_radio.query == "радио маяк");
    const auto play = quick_command_from_transcript("включи на youtube северное сияние");
    assert(play.command == QuickCommand::YouTube && play.query == "северное сияние");
    assert(quick_command_from_transcript("включи радио").command == QuickCommand::RadioPlay);
    assert(quick_command_from_transcript("включи радио").query.empty());
    const auto r_named = quick_command_from_transcript("включи радио маяк");
    assert(r_named.command == QuickCommand::RadioPlay && r_named.query == "маяк");
    assert(quick_command_from_transcript("следующая радиостанция").command == QuickCommand::RadioNext);
    assert(quick_command_from_transcript("предыдущая станция").command == QuickCommand::RadioPrev);
    assert(quick_command_from_transcript("выключи радио").command == QuickCommand::RadioStop);
    assert(quick_command_from_transcript("выключи таймер!").command == QuickCommand::AlarmStop);
    assert(quick_command_from_transcript("стоп").command == QuickCommand::Stop);
    assert(quick_command_from_transcript("стоп таймер").command == QuickCommand::AlarmStop);
    assert(quick_command_from_transcript("перемотай на двадцать одну секунду назад").seconds == -21);
    assert(quick_command_from_transcript("перемотай вперёд на сорок две секунды").seconds == 42);
    // A generic stop also controls music. Ringing takes precedence in
    // dispatch_ringing_stop, covered in alarm_stop_policy_test.
    assert(quick_command_from_transcript("хватит").command == QuickCommand::Stop);
    assert(quick_command_from_transcript("отбой").command == QuickCommand::AlarmStop);
    assert(quick_command_from_transcript("останови будильник").command == QuickCommand::AlarmStop);

    for (const auto* phrase : {"выключи таймер!", "отключи таймер", "останови таймер", "стоп таймер",
                               "сбрось таймер", "убери таймер", "выруби таймер, пожалуйста"}) {
        const auto action = quick_command_from_transcript(phrase);
        assert(action.command == QuickCommand::AlarmStop && action.alarm_target == AlarmTarget::Timer);
    }
    for (const auto* phrase : {"выключи будильник", "отключи будильник", "останови будильник", "стоп будильник"}) {
        const auto action = quick_command_from_transcript(phrase);
        assert(action.command == QuickCommand::AlarmStop && action.alarm_target == AlarmTarget::Alarm);
    }
    for (const auto* phrase : {"хватит", "выключи", "отбой"})
        assert(quick_command_from_transcript(phrase).alarm_target == AlarmTarget::Any);
    for (const auto* phrase : {"не выключи будильник", "выключи таймер?", "выключи таймер потом",
                               "«выключи таймер»", "\"стоп будильник\"", "отключи будильник на завтра"})
        assert(quick_command_from_transcript(phrase).command == QuickCommand::None);

    QuietSpeech voiced, unvoiced, silence, noise_floor;
    std::array<int16_t, 320> frame{};
    std::mt19937 random(25);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);

    for (int block = 0; block < 15; ++block) {
        silence.observe(frame.data(), frame.size(), 25.0f);
    }
    for (int block = 0; block < 15; ++block) {
        for (size_t i = 0; i < frame.size(); ++i) {
            frame[i] = static_cast<int16_t>((300 + block * 23) * std::sin(i * 0.061f));
        }
        voiced.observe(frame.data(), frame.size(), 35.0f);
        for (auto& sample : frame) sample = static_cast<int16_t>((380 + block * 18) * noise(random));
        unvoiced.observe(frame.data(), frame.size(), 40.0f);
        noise_floor.observe(frame.data(), frame.size(), 500.0f);
    }
    assert(!silence.detected() && !voiced.detected() && !noise_floor.detected());
    assert(unvoiced.detected());
}
