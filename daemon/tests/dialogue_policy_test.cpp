#include "assistant/dialogue_policy.hpp"
#include <cassert>
#include <iostream>

int main() {
    using namespace openstation::dialogue;
    using F = FollowUp;
    assert(decide("Сколько времени?", "Сейчас 23:07.") == F::End);
    assert(decide("Какие будильники?", "Один будильник, завтра в 14:00.") == F::End);
    assert(decide("Какая погода?", "Сейчас минус три. Что-нибудь ещё?") == F::End);
    assert(decide("Объясни, откуда снег", "Почему он белый? Снежинки рассеивают свет.") == F::End);
    assert(decide("Прочитай сообщение", "Он спросил «Как дела?»") == F::End);
    assert(decide("Что на экране?", "Кнопка «Продолжить?»") == F::End);
    assert(decide("Поставь таймер", "На сколько минут? \r\n") == F::Question);
    assert(decide("Включи кино", "Есть два варианта. Какой год выбрать?") == F::Question);
    assert(decide("Поставь будильник", "На какое время?") == F::Question);
    assert(decide("Давай поговорим о космосе", "Я слушаю.") == F::Conversation);
    assert(decide("Макс, не отключайся.", "Хорошо.", "Макс") == F::Conversation);
    assert(decide("Повтори «Давай поговорим»", "Давай поговорим.") == F::End);
    assert(decide("Сколько времени? Больше не слушай.", "Сейчас 10 утра. А где ты?") == F::End);
    assert(decide("Сколько времени? Дальше не слушай.", "Что ещё уточнить?") == F::End);
    assert(decide("Ответь и закончи разговор", "Еще что-то?") == F::End);
    assert(decide("Нет, спасибо", "Готово.") == F::End);
    assert(decide("Спасибо", "О чём ещё поговорим?") == F::End);
    assert(decide("Не отключайся", "") == F::End);
    assert(decide("", "Слушаю.") == F::Question);
    assert(decide("Разбуди", "Уточни, пожалуйста, время.") == F::Question);
    assert(decide("Set the alarm", "For what time?") == F::Question);
    assert(decide("How cold?", "It's sunny today. Anything else?") == F::End);
    assert(!listen(F::End, 4, false, true));
    assert(!listen(F::Question, 4, true, true));
    assert(!listen(F::Question, 0, false, true));
    assert(!listen(F::Question, 4, false, false)); // web text never enables the mic
    assert(listen(F::Question, 4, false, true));
    assert(listen(F::Conversation, 4, false, true));
    assert(listen(F::Retry, 4, false, true));
    assert(listen(F::Greeting, 8, false, false));
    assert(!listen(F::Greeting, 0, false, false));
    assert(!listen(F::Retry, 4, true, true));
    // No decision is sticky across the two responses to a single task.
    assert(listen(decide("Поставь таймер", "На сколько?"), 4, false, true));
    assert(!listen(decide("На пять минут", "Запустила таймер на пять минут."), 4, false, true));
    std::cout << "PASS adaptive dialogue and bounded voice follow-up\n";
}
