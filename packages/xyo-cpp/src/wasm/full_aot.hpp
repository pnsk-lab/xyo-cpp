// Full-script resumable Web AOT. No interpreter/compat calls are permitted.
#pragma once
#include "../core/json.hpp"
#include <memory>
#include <string>
namespace xyo { class Blocks; struct Block; class Thread; struct Runtime;
namespace wasm {
// Stable semantic helper ABI, not Scratch opcode dispatch. The emitted Wasm
// embeds helper IDs/branch PCs; source graphs are never interpreted at run time.
enum class FullHelper : int {
    Constant, Variable, SetVariable, ChangeVariable,
    Add, Subtract, Multiply, Divide, Modulo, Round, Math,
    Less, Greater, Equal, And, Or, Not, Random,
    Join, Letter, Length, Contains,
    ListAdd, ListDelete, ListClear, ListInsert, ListReplace,
    ListItem, ListIndex, ListLength, ListContains, ListContents, Monitor,
    Move, GotoXY, SetX, SetY, ChangeX, ChangeY, TurnRight, TurnLeft, PointDir,
    GetX, GetY, GetDirection, Goto, PointTowards, Bounce, RotationStyle,
    Say, Think, Show, Hide, Costume, NextCostume, Backdrop, NextBackdrop,
    ChangeEffect, SetEffect, ClearEffects, ChangeSize, SetSize, GetSize,
    CostumeName, BackdropName, FrontBack, Layers,
    PenUp, PenDown, PenClear, PenStamp, PenColor, PenSize, PenChangeSize,
    PenParam, PenChangeParam,
    MouseX, MouseY, MouseDown, KeyPressed, Timer, ResetTimer,
    Answer, Username, Loudness, Days, Current, Touching, TouchingColor,
    ColorsTouching, Distance, SensingOf, DragMode,
    WaitBegin, WaitPoll, Broadcast, BroadcastWaitBegin, BroadcastWaitPoll,
    StopAll, StopScript, StopOthers, Clone, DeleteClone,
    Call, Return, LoopRound, ToBoolean, IsWarp,
    GlideBegin, GlidePoll, SayBegin, ThinkBegin,
    PlaySound, PlaySoundBegin, StopSounds, SetVolume, ChangeVolume, Volume,
    SetSoundEffect, ChangeSoundEffect, ClearSoundEffects,
    AskBegin, PromisePoll, Counter, IncrementCounter, ClearCounter,
    BackdropWaitBegin, BackdropWaitPoll, PenLegacy, HatGreater, EdgeTest,
    ArgumentFallback, Music
};
// f(i32 registers)->i32. registers[0] is the next compiled PC, all other
// words are exact tagged Value registers. Return 0=continue,1=yield,2=done,
// 3=edge predicate accepted (body is queued for the next scheduler slice).
// Branches, loops, calls and yield continuations are emitted as Wasm code.
JsonValue compileFullAot(Blocks&, const Block*, std::string& error);
struct HotCode;
std::shared_ptr<HotCode> restoreFullAot(const JsonValue& record);
void resumeFullAot(Thread&, Runtime&);
void prepareFullAotHat(Thread&, Runtime&);
bool fullAotActive();
}
}
extern "C" int32_t xyo_full_aot_g(int32_t context, int32_t mailbox);
