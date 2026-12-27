#include "hw/playback_gap_policy.hpp"
#include "hw/voice_speaker.hpp"

#include <cassert>

int main() {
    using namespace openstation;

    assert(speaker_port("  - id:  2\n  - type: AUDIO_DEVICE_OUT_SPEAKER\n")==0);
    assert(speaker_port("- Available output devices:\n  - id:  877\n  - type: AUDIO_DEVICE_OUT_AUX_DIGITAL\n"
                        "  - id:  2\n  - tag name: Speaker\n  - type: AUDIO_DEVICE_OUT_SPEAKER   \n")==2);
    assert(speaker_port("- Available output devices:\n  - id:  3\n  - type: AUDIO_DEVICE_OUT_SPEAKER_SAFE\n"
                        "- Available input devices:\n - id: 4\n - type: AUDIO_DEVICE_OUT_SPEAKER")==0);
    assert(speaker_port("- Available output devices:\n  - id:  invalid\n  - type: AUDIO_DEVICE_OUT_SPEAKER\n")==0);
    int edges=0;
    std::function<void(bool)> toggle=[&](bool on){ assert(on==(edges==0)); ++edges; };
    { VoiceSpeakerScope normal(toggle,false); }
    assert(edges==0);
    { VoiceSpeakerScope speech(toggle,true); assert(edges==1); }
    assert(edges==2);
    PlaybackKeepaliveTracker tracker;
    // Phase 1: drains 200 ms tail before signaling playback finished
    for (int ms = 20; ms <= 200; ms += 20) {
        assert(tracker.on_empty_step(20) == PlaybackGapAction::DrainTail);
        assert(!tracker.consume_tail_done_edge());
    }

    // Phase 2: marks tail finished once and holds stream warm through 600 ms
    assert(tracker.on_empty_step(20) == PlaybackGapAction::WarmIdle);
    assert(tracker.consume_tail_done_edge());
    assert(!tracker.consume_tail_done_edge());
    for (int ms = 240; ms <= 600; ms += 20) {
        assert(tracker.on_empty_step(20) == PlaybackGapAction::WarmIdle);
        assert(!tracker.consume_tail_done_edge());
    }

    // Phase 3: closes stream only after full warm window expires
    assert(tracker.on_empty_step(20) == PlaybackGapAction::CloseStream);

    // Arrival of another TTS chunk resets drain + warm keepalive state cleanly
    tracker.on_real_audio();
    assert(tracker.empty_ms == 0);
    assert(!tracker.tail_reported_done);
    assert(tracker.on_empty_step(20) == PlaybackGapAction::DrainTail);
    return 0;
}
