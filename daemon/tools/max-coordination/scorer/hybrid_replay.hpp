#pragma once

#include <cstdint>
#include <cstdio>
#include <initializer_list>

// Model-free, one-shot checks against the isolated native HybridState reducer.
// Never run a request, call a callback or apply the returned actions.
namespace scorer::hybrid {
enum Source : int { Local, Server };
enum Event : int { Begin, Done, RecognitionError, Validated, Error, Reply, Rejected, PreferServer, PreferLocal };
enum Action : int { Cancel, Continue, NotifyBegin, NotifyDone, NotifyFailure, NotifyError, NotifyResponse, NotifyServer };

struct State {
    unsigned char started, completed, validated, padding;
    int local, server;
};
struct Output {
    const int* begin;
    const int* end;
    const int* capacity;
};
static_assert(sizeof(State) == 12 && sizeof(Output) == 24);
using Transition = Output (*)(State*, int, int);
struct Step {
    Source source;
    Event event;
    std::initializer_list<Action> expected;
};

inline bool replay(Transition transition, const char* label, std::initializer_list<Step> steps) {
    constexpr const char* actions[] = {
        "CANCEL_UNIPROXY", "CONTINUE_UNIPROXY", "NOTIFY_RECOGNITION_BEGIN", "NOTIFY_RECOGNITION_DONE",
        "NOTIFY_RECOGNITION_ERROR", "NOTIFY_ERROR", "NOTIFY_RESPONSE", "NOTIFY_SERVER_RESPONSE"
    };
    State state{};
    std::printf("%s", label);
    for (const auto& step : steps) {
        const auto result = transition(&state, step.source, step.event);
        const auto start = reinterpret_cast<std::uintptr_t>(result.begin);
        const auto end = reinterpret_cast<std::uintptr_t>(result.end);
        if (end < start || end - start != step.expected.size() * sizeof(int) ||
            (!start && end) || end > reinterpret_cast<std::uintptr_t>(result.capacity)) return false;
        // A small fixed set of ABI-owned vectors. The short-lived process
        // releases them on exit, never passing them to a different allocator.
        std::printf(" [");
        const int* it = result.begin;
        for (Action expected : step.expected) {
            if (*it != expected) return false;
            std::printf("%s%s", it == result.begin ? "" : ",", actions[expected]);
            ++it;
        }
        std::printf("]");
    }
    std::puts("");
    return true;
}

inline bool check(std::uintptr_t base) {
    // HybridRequest +0x628, caller at 0x2b764fc, HybridState::onRequestEvent.
    // 3 is an *internal* event. Both timeout and validation can generate it.
    // NOTIFY_RESPONSE alone does not identify a speaker or a selected handler.
    auto transition = reinterpret_cast<Transition>(base + 0x2c2cb5c);
    return replay(transition, "validation-first", {
               {Server, Validated, {}}, {Local, Reply, {Cancel, NotifyResponse}}}) &&
           replay(transition, "local-first", {
               {Local, Reply, {}}, {Server, Validated, {Cancel, NotifyResponse}}}) &&
           replay(transition, "recognition-completed", {
               {Server, Begin, {NotifyBegin}}, {Server, Done, {}}, {Local, Reply, {}}}) &&
           replay(transition, "after-recognition-and-validation", {
               {Server, Begin, {NotifyBegin}}, {Server, Done, {}}, {Server, Validated, {}},
               {Local, Reply, {NotifyDone, Cancel, NotifyResponse}}}) &&
           replay(transition, "local-rejection", {{Local, Rejected, {Cancel, NotifyError}}}) &&
           replay(transition, "local-error", {{Local, Error, {Continue}}}) &&
           replay(transition, "recognition-error", {{Local, RecognitionError, {Continue}}}) &&
           replay(transition, "prefer-server", {{Local, PreferServer, {Continue}}}) &&
           replay(transition, "late-local", {
               {Server, Validated, {}}, {Local, PreferServer, {Continue}},
               {Local, PreferLocal, {Cancel, NotifyResponse}}}) &&
           replay(transition, "server-after-error", {
               {Local, Error, {Continue}}, {Server, Reply, {NotifyResponse}}}) &&
           // Both recognizers finished. No completion or action below is
           // delivered. A real caller can also stop consuming events earlier.
           replay(transition, "local-ready", {
               {Server, Begin, {NotifyBegin}}, {Local, Begin, {}}, {Local, Done, {}},
               {Server, Done, {NotifyDone}}, {Local, Reply, {}}, {Server, Validated, {Cancel, NotifyResponse}}}) &&
           replay(transition, "priority-timer", {
               {Server, Begin, {NotifyBegin}}, {Local, Begin, {}}, {Local, Done, {}},
               {Server, Done, {NotifyDone}}, {Local, PreferServer, {Continue}},
               {Server, Validated, {}}, {Local, PreferLocal, {Cancel, NotifyResponse}}}) &&
           replay(transition, "priority-server", {
               {Server, Begin, {NotifyBegin}}, {Local, Begin, {}}, {Local, Done, {}},
               {Server, Done, {NotifyDone}}, {Local, PreferServer, {Continue}},
               {Server, Validated, {}}, {Server, Reply, {NotifyServer}}}) &&
           replay(transition, "refusal-after-continue", {
               {Server, Begin, {NotifyBegin}}, {Local, Begin, {}}, {Local, Done, {}},
               {Server, Done, {NotifyDone}}, {Local, Error, {Continue}}, {Local, Rejected, {Cancel, NotifyError}}}) &&
           replay(transition, "both-replies-before-validation", {
               {Local, Reply, {}}, {Server, Reply, {NotifyResponse}}, {Server, Validated, {}}}) &&
           replay(transition, "opposite-order", {
               {Server, Reply, {}}, {Local, Reply, {NotifyResponse}}, {Server, Validated, {}}}) &&
           replay(transition, "offline-after-local", {
               {Local, Reply, {}}, {Server, Error, {NotifyResponse}}}) &&
           // Deliberate duplicate / late inputs to the reducer. These are not
           // evidence that the SDK delivers the corresponding sequence live.
           replay(transition, "duplicate-before-local", {
               {Server, Validated, {}}, {Server, Validated, {}}, {Local, Reply, {Cancel, NotifyResponse}}}) &&
           replay(transition, "duplicate-after-local", {
               {Local, Reply, {}}, {Server, Validated, {Cancel, NotifyResponse}},
               {Server, Validated, {Cancel, NotifyResponse}}}) &&
           replay(transition, "refusal-after-validation", {
               {Local, Reply, {}}, {Server, Validated, {Cancel, NotifyResponse}},
               {Local, Rejected, {Cancel, NotifyError}}});
}
} // namespace scorer::hybrid
