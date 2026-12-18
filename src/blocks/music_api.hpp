// Fixed, typed semantic entry point shared by interpreter and compiled hosts.
#pragma once
#include <cstdint>

namespace xyo {
class Thread;
struct Runtime;
namespace musicrt {
// Modes: 0 note(a=NOTE,b=BEATS), 1 drum(a=DRUM,b=BEATS),
// 2 rest(a=BEATS), 3 instrument(a=INSTRUMENT), 4 setTempo(a=TEMPO),
// 5 changeTempo(a=TEMPO), 6 getTempo(), 7 MIDI instrument(a=INSTRUMENT),
// 8 MIDI drum(a=DRUM,b=BEATS). Inputs/return are exact Scratch Value bits.
// Note/drum/rest may enqueue PROMISE_WAIT; this facade never enters a Fiber.
// An invalid mode returns Value::undefined() without side effects.
uint64_t invoke(Thread& thread, Runtime& runtime, int mode,
                uint64_t a, uint64_t b);
} // namespace musicrt
} // namespace xyo
