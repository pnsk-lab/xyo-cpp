#pragma once

namespace xyo {
class Runtime;
class Target;
class Thread;

bool musicPlayNoteBegin(Runtime& rt, Target& target, Thread* thread,
                        double note, double beats);
bool musicPlayDrumBegin(Runtime& rt, Target& target, Thread* thread,
                        double drum, double beats, bool midi);
bool musicRestBegin(Runtime& rt, Thread* thread, double beats);
void musicSetInstrument(Target& target, double instrument);
void musicMidiSetInstrument(Target& target, double instrument);
void musicSetTempo(Runtime& rt, double tempo);
void musicChangeTempo(Runtime& rt, double delta);
double musicGetTempo(const Runtime& rt);

} // namespace xyo
