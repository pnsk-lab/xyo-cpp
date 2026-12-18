// Scratch 3 music extension: timing and MIDI-backed sound via AudioAPI.
// Audio rendering is optional; all block semantics work in headless mode.
#include "core.hpp"
#include "music_api.hpp"
#include "music_shared.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "../core/cast.hpp"
#include "../engine/block_utility.hpp"
#include "../engine/runtime.hpp"
#include "../engine/sequencer.hpp"
#include "../engine/thread.hpp"
#include "../model/target.hpp"

namespace xyo {
namespace {
constexpr std::array<int, 21> kPrograms = {
    0, 4, 19, 24, 26, 32, 45, 48, 56, 71, 65,
    73, 74, 68, 52, 11, 9, 13, 47, 80, 88
};

constexpr std::array<int, 128> kMidiInstrumentToScratch = {
    1, 1, 1, 1, 2, 2, 4, 4, 17, 17, 17, 16, 19, 16, 17, 17,
    3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 5, 5, 5, 5, 5, 5,
    6, 6, 6, 6, 6, 6, 6, 6, 8, 8, 8, 8, 8, 7, 8, 19,
    8, 8, 8, 8, 15, 15, 15, 19, 9, 9, 9, 9, 9, 9, 9, 9,
    11, 11, 11, 11, 14, 14, 14, 10, 12, 12, 13, 13, 13, 13, 12, 12,
    20, 20, 20, 20, 20, 20, 20, 20, 21, 21, 21, 21, 21, 21, 21, 21,
    21, 21, 21, 21, 21, 21, 21, 21, 4, 4, 4, 4, 17, 14, 8, 10,
    17, 17, 18, 19, 1, 1, 1, 1, 21, 21, 21, 21, 21, 21, 21, 21
};
constexpr std::array<int, 47> kMidiDrumToScratch = {
    1, 1, 2, 0, 7, 0, 1, 5, 1, 5, 1, 4, 1, 1, 3, 1,
    4, 3, 4, 6, 3, 10, 3, 16, 4, 12, 12, 13, 13, 13, 12, 12,
    10, 10, 14, 14, 17, 17, 15, 15, 8, 9, 9, 17, 17, 11, 11
};

// Standard GM percussion key corresponding to Scratch's 18-item menu.
// Some original Scratch drum samples are pitched/processed; these are
// timbral approximations, not sample-identical reproductions.
constexpr std::array<int, 18> kDrums = {
    38, 36, 42, 46, 49, 47, 51, 39, 75,
    60, 54, 56, 76, 77, 81, 80, 37, 35
};

double numericValue(double value) {
    return std::isfinite(value) ? value : 0.0;
}
double numeric(const ArgValues& args, const char* name) {
    return numericValue(cast::toNumber(args.get(name)));
}
int wrapIndex(double number, int count) {
    const int index = static_cast<int>(std::round(
        std::clamp(number, -1000000.0, 1000000.0))) - 1;
    return (index % count + count) % count;
}
int selectedInstrument(const Target& t) {
    return std::clamp(t.musicInstrument, 0, int(kPrograms.size()) - 1);
}
double beatSeconds(double beats, const Runtime& rt) {
    const Target* stage = rt.getTargetForStage();
    const double bpm = stage ? std::clamp(stage->tempo, 20.0, 500.0) : 60.0;
    return 60.0 / bpm * std::clamp(numericValue(beats), 0.0, 100.0);
}
void waitSeconds(Runtime& rt, Thread* thread, double seconds) {
    // Reuse the same one-shot asynchronous wait queue as say-for-seconds.
    // No note is replayed on a scheduler resume, unlike an eager yield.
    Runtime::WaitEntry wait;
    wait.thread = thread;
    wait.deadlineMs = rt.currentMSecs + seconds * 1000.0;
    rt.enqueueWait(wait);
    rt.transitionThread(*thread, STATUS_PROMISE_WAIT);
}
} // namespace

bool musicPlayNoteBegin(Runtime& rt, Target& target, Thread* thread,
                        double noteValue, double beats) {
    const double seconds = beatSeconds(beats, rt);
    if (seconds <= 0) return false;
    const int note = int(std::round(std::clamp(numericValue(noteValue), 0.0, 130.0)));
    if (rt.audioEngine)
        rt.audioEngine->playMusicNote(kPrograms[selectedInstrument(target)],
                                      std::clamp(note, 0, 127), seconds,
                                      std::clamp(target.volume, 0.0, 100.0) / 100.0,
                                      false);
    waitSeconds(rt, thread, seconds);
    return true;
}

bool musicPlayDrumBegin(Runtime& rt, Target& target, Thread* thread,
                        double drumValue, double beats, bool midi) {
    const double seconds = beatSeconds(beats, rt);
    const int drumIndex = midi
        ? kMidiDrumToScratch[std::clamp(
            int(std::round(numericValue(drumValue))), 35, 81) - 35]
        : wrapIndex(numericValue(drumValue), int(kDrums.size()));
    const int key = kDrums[drumIndex];
    if (rt.audioEngine)
        rt.audioEngine->playMusicNote(0, key, std::max(seconds, 0.02),
                                      std::clamp(target.volume, 0.0, 100.0) / 100.0,
                                      true);
    waitSeconds(rt, thread, seconds);
    return true;
}

bool musicRestBegin(Runtime& rt, Thread* thread, double beats) {
    waitSeconds(rt, thread, beatSeconds(beats, rt));
    return true;
}

void musicSetInstrument(Target& target, double instrument) {
    target.musicInstrument = wrapIndex(numericValue(instrument),
                                       int(kPrograms.size()));
}

void musicMidiSetInstrument(Target& target, double instrument) {
    const int gm = std::clamp(int(std::round(numericValue(instrument))),
                              1, 128) - 1;
    target.musicInstrument = kMidiInstrumentToScratch[gm] - 1;
}

void musicSetTempo(Runtime& rt, double tempo) {
    if (Target* stage = rt.getTargetForStage())
        stage->tempo = std::clamp(numericValue(tempo), 20.0, 500.0);
}

void musicChangeTempo(Runtime& rt, double delta) {
    if (Target* stage = rt.getTargetForStage())
        stage->tempo = std::clamp(stage->tempo + numericValue(delta), 20.0, 500.0);
}

double musicGetTempo(const Runtime& rt) {
    const Target* stage = rt.getTargetForStage();
    return stage ? stage->tempo : 60.0;
}

namespace {
Value playNote(const ArgValues& args, BlockUtility& util) {
    musicPlayNoteBegin(*util.runtime(), *util.target(), util.thread,
                       numeric(args, "NOTE"), numeric(args, "BEATS"));
    return Value::undefined();
}
Value drum(const ArgValues& args, BlockUtility& util) {
    musicPlayDrumBegin(*util.runtime(), *util.target(), util.thread,
                       numeric(args, "DRUM"), numeric(args, "BEATS"), false);
    return Value::undefined();
}
Value midiDrum(const ArgValues& args, BlockUtility& util) {
    musicPlayDrumBegin(*util.runtime(), *util.target(), util.thread,
                       numeric(args, "DRUM"), numeric(args, "BEATS"), true);
    return Value::undefined();
}
Value rest(const ArgValues& args, BlockUtility& util) {
    musicRestBegin(*util.runtime(), util.thread, numeric(args, "BEATS"));
    return Value::undefined();
}
Value instrument(const ArgValues& args, BlockUtility& util) {
    musicSetInstrument(*util.target(), numeric(args, "INSTRUMENT"));
    return Value::undefined();
}
Value midiInstrument(const ArgValues& args, BlockUtility& util) {
    musicMidiSetInstrument(*util.target(), numeric(args, "INSTRUMENT"));
    return Value::undefined();
}
Value setTempo(const ArgValues& args, BlockUtility& util) {
    musicSetTempo(*util.runtime(), numeric(args, "TEMPO"));
    return Value::undefined();
}
Value changeTempo(const ArgValues& args, BlockUtility& util) {
    musicChangeTempo(*util.runtime(), numeric(args, "TEMPO"));
    return Value::undefined();
}
Value getTempo(const ArgValues&, BlockUtility& util) {
    return Value::num(musicGetTempo(*util.runtime()));
}
Value menu(const ArgValues& args, BlockUtility&) {
    return args.vals.empty() ? Value::undefined() : args.vals.begin()->second;
}
} // namespace

namespace musicrt {
uint64_t invoke(Thread& thread, Runtime& runtime, int mode,
                uint64_t a, uint64_t b) {
    ArgValues args;
    BlockUtility util;
    util.thread = &thread;
    util.sequencer = runtime.sequencer.get();
    // Call the canonical implementation directly. No Scratch opcode lookup,
    // interpreter step, or reimplementation of timing/audio semantics.
    switch (mode) {
    case 0:
        args.vals["NOTE"] = Value{a};
        args.vals["BEATS"] = Value{b};
        return playNote(args, util).bits;
    case 1:
        args.vals["DRUM"] = Value{a};
        args.vals["BEATS"] = Value{b};
        return drum(args, util).bits;
    case 2:
        args.vals["BEATS"] = Value{a};
        return rest(args, util).bits;
    case 3:
        args.vals["INSTRUMENT"] = Value{a};
        return instrument(args, util).bits;
    case 4:
        args.vals["TEMPO"] = Value{a};
        return setTempo(args, util).bits;
    case 5:
        args.vals["TEMPO"] = Value{a};
        return changeTempo(args, util).bits;
    case 6:
        return getTempo(args, util).bits;
    case 7:
        args.vals["INSTRUMENT"] = Value{a};
        return midiInstrument(args, util).bits;
    case 8:
        args.vals["DRUM"] = Value{a};
        args.vals["BEATS"] = Value{b};
        return midiDrum(args, util).bits;
    default:
        return Value::undefined().bits;
    }
}
} // namespace musicrt

void registerMusicBlocks(Runtime& rt) {
    rt.registerPrimitive("music_playNoteForBeats", playNote);
    rt.registerPrimitive("music_playDrumForBeats", drum);
    rt.registerPrimitive("music_midiPlayDrumForBeats", midiDrum);
    rt.registerPrimitive("music_restForBeats", rest);
    rt.registerPrimitive("music_setInstrument", instrument);
    rt.registerPrimitive("music_midiSetInstrument", midiInstrument);
    rt.registerPrimitive("music_setTempo", setTempo);
    rt.registerPrimitive("music_changeTempo", changeTempo);
    rt.registerPrimitive("music_getTempo", getTempo);
    rt.registerPrimitive("music_menu_DRUM", menu);
    rt.registerPrimitive("music_menu_INSTRUMENT", menu);
}
} // namespace xyo
