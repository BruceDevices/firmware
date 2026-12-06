#include "system_sounds.h"
#include "modules/others/audio.h"
#include <globals.h>

namespace {

inline bool systemSoundsOn() {
    // soundEnabled is already checked inside _tone()
    return bruceConfig.systemSoundsEnabled != 0;
}

// (frequency in Hz, duration in ms)
struct Note {
    unsigned int freqHz;
    unsigned long ms;
};

void playNotes(const Note *notes, size_t count, PlaybackMode mode = PLAYBACK_ASYNC) {
    for (size_t i = 0; i < count; i++) { _tone(notes[i].freqHz, notes[i].ms, mode); }
}

} // namespace

void soundSystemNavigate() {
    if (!systemSoundsOn()) return;
    // Short async tick so fast scrolling does not lag
    _tone(1800, 6, PLAYBACK_ASYNC);
}

void soundSystemConfirm() {
    if (!systemSoundsOn()) return;
    static const Note notes[] = {
        {1100, 14},
        {1900, 20}
    };
    playNotes(notes, 2);
}

void soundSystemBack() {
    if (!systemSoundsOn()) return;
    static const Note notes[] = {
        {1500, 14},
        {900,  18}
    };
    playNotes(notes, 2);
}

void soundSystemBoot() {
    if (!systemSoundsOn()) return;
    static const Note notes[] = {
        {523, 50}, // C5
        {784, 50}, // G5
        {1047, 80} // C6
    };
    playNotes(notes, 3, PLAYBACK_BLOCKING);
}

void soundSystemShutdown() {
    if (!systemSoundsOn()) return;
    // Boot jingle reversed
    static const Note notes[] = {
        {1047, 60}, // C6
        {784,  60}, // G5
        {523,  120} // C5
    };
    // Blocking: must finish before power off / sleep
    playNotes(notes, 3, PLAYBACK_BLOCKING);
}
