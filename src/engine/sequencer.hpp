// xyo-cpp: engine/sequencer.js 相当。
#pragma once

#include <atomic>
#include <memory>
#include <unordered_map>
#include <vector>

#include "pool.hpp"
#include "thread.hpp"
#include "timer.hpp"

namespace xyo {

struct Runtime;
struct Block;
namespace wasm { class NestedJitCache; }
struct DepGraph;
struct AccessSet;
class Fiber;
class WarpClockWatchdog;
struct NativeSourceHandoff;

class Sequencer {
public:
    explicit Sequencer(Runtime& rt);
    ~Sequencer();

    /// Available only while stepThreads() is executing with a steady clock.
    std::atomic<int64_t>* sampledWarpClock() const;
    std::atomic<int64_t>* sampledWarpDeadline() const;
    std::atomic<int64_t>* sampledUnixClock() const;
    std::atomic<uint64_t>* sampledUnixDays() const;

    Runtime& runtime;
    Timer timer;
    /// Opt-in deterministic replacement for the scheduler's wall-clock work
    /// budget (XYO_SCHED_WORK_PASSES). Zero keeps production real-time mode.
    uint32_t deterministicWorkPassLimit = 0;
    double deterministicWorkNowMs = 0.0;
    // Incremented at every tick and after actual Scratch thread progress.
    // This avoids per-variable write barriers, and intentionally over-wakes
    // waiters when an unrelated script runs.
    std::atomic<uint64_t> eventProgressEpoch{0};
    bool eventSchedulerEnabled() const;
    void armEventWait(Thread& thread, uintptr_t site);
    Thread* activeThread = nullptr;

    /// JS: `const threads = this.runtime.threads` — パス中に掴んだ配列。
    /// stopAll() で runtime.threads が新配列に置き換わっても旧配列を
    /// 反復し続けられるようポインタ経由にする（stopAll が書き換える）。
    std::vector<Thread*>* stepping = nullptr;
    /// detach された旧スレッド配列の寿命管理（stepThreads 生存期間中）
    std::vector<std::unique_ptr<std::vector<Thread*>>> detachedLists;

    /// warp スレッドの時間予算（`Runtime::warpTimeMs`、TurboWarp の
    /// `WARP_TIME` = 500ms 相当）を使い切ったか。`Runtime::dangerMode`
    /// では予算が無制限（+inf）なので常に false = 時間では譲らない。
    bool warpBudgetExhausted(const Thread& thread) const;

    /// 全スレッドを 1 ティック分ステップ。完了スレッドを返す。
    std::vector<Thread*> stepThreads();
    // Stable completion compaction; never reclaims pending broadcast joins.
    void compactFinishedThreads(std::vector<Thread*>& doneThreads);
    // Run one order-preserving scheduler pass; retains the live thread-list
    // iteration semantics required by broadcast restarts and stopAll().
    size_t runSchedulerPass(bool ranFirstTick, bool eventDriven,
                            bool isolatedWatch, bool allowParallel,
                            std::vector<Thread*>& doneThreads);
    struct ParFlush {
        bool stopped = false;     // 完了/破棄スレッドあり
        size_t active = 0;        // 実行後も RUNNING のスレッド数
    };
    // Dispatch one running/yielded thread without changing the order of
    // observable Scratch effects. A queued parallel thread is counted at flush.
    ParFlush dispatchReadyThread(Thread& thread, bool eventDriven,
                                 bool isolatedWatch, bool allowParallel);
    /// 1 スレッドを可能な限り進める。
    void stepThread(Thread& thread);
    /// stack.size() > minDepth の間だけ進める（JIT compat 入力評価用）
    // Optional top-level checkpoint stops *before* the selected block.
    // yielded is set when an interpreter scheduling checkpoint was reached,
    // even when its status is normalized back to STATUS_RUNNING.
    void stepThreadBound(Thread& thread, size_t minDepth,
                         const std::string* stopAt = nullptr,
                         bool* yielded = nullptr);
    // Called only from execute() after the interpreter has resolved its
    // BlockCached. Avoid a second block lookup on every interpreted opcode.
    bool tryNestedWasm(Thread& thread, const BlockCached& cached,
                       std::string& pastEndId);
    bool nestedWarpOnly() const noexcept { return nestedWarpOnly_; }
    /// コンパイル済みスレッドを fiber 経由で進める
    void jitStepThread(Thread& thread);
    // Transfer a suspended native LLVM CallFrame, its immutable source-PC
    // decoder and independently rooted arguments to the scheduler. The
    // result is data only; arbitrary SSA/effect resumption is unsupported.
    std::unique_ptr<NativeSourceHandoff> captureNativeSourceHandoff(
        const Thread& thread) const;
    // Strict opt-in conversion from a validated native repeat yield to an
    // interpreter loop frame. On rejection the native Fiber is untouched.
    bool adoptSimpleNativeSourceHandoff(
        Thread& thread, const NativeSourceHandoff& handoff);
    // Explicitly attached shared-IR numeric continuation, experimental.
    void numericStepThread(Thread& thread);
    void stepToBranch(Thread& thread, int branchNum, bool isLoop);
    void stepToProcedure(Thread& thread, const std::string& procedureCode);
    void retireThread(Thread& thread);

    // --- 並列実行（スレッド間メモリ依存グラフ）---
    /// 並列機能有効か（XYO_PAR=0 で無効化）
    bool parallelEnabled() const;
    /// このスレッドを並列バッチに入れられるか（JIT 済み・依存解析が
    /// worker-safe。yield する fiber も可）
    bool parallelEligible(Thread& t) const;
    /// flushParBatch の実行後帳簿
    /// 溜まった適格スレッドを実行（独立グループはワーカー並列、
    /// 衝突グループ内は spawn 順直列）
    ParFlush flushParBatch();
    /// XYO_DEPGRAPH 環境変数で衝突グラフを DOT 出力
    void dumpDepGraph(const DepGraph& g,
                      const std::vector<Thread*>& batch);

    struct ParallelStats {
        uint64_t batches = 0, dispatches = 0, threads = 0, groups = 0;
        uint64_t chainedPasses = 0;
        uint64_t genericComponentCandidates = 0;
        uint64_t genericComponentChained = 0;
        uint64_t genericComponentThreads = 0;
    };
    const ParallelStats& parallelStats() const { return parStats_; }

    struct WaitReadyStats {
        uint64_t deferredSlots = 0;
        uint64_t sparsePasses = 0;
        uint64_t scannedWaiters = 0;
        uint64_t frameRechecks = 0;
    };
    const WaitReadyStats& waitReadyStats() const { return waitReadyStats_; }
    // Measured calls to the beta's native one-shot scalar batch entry.
    uint64_t megaScalarBatchCalls() const { return megaScalarBatchCalls_; }
    uint64_t megaScalarBatchThreads() const {
        return megaScalarBatchThreads_;
    }
    uint64_t megaSingleFastCalls() const { return megaSingleFastCalls_; }
    uint64_t megaRepeatBurstCalls() const { return megaRepeatBurstCalls_; }
    uint64_t megaRepeatBurstTurns() const { return megaRepeatBurstTurns_; }
    uint64_t megaMultiBurstCalls() const { return megaMultiBurstCalls_; }
    uint64_t megaMultiBurstTurns() const { return megaMultiBurstTurns_; }

private:
    bool tryMegaMultiRepeatBurst();
    bool tryMegaRepeatBurst();
    bool tryMegaScalarBatch(size_t start, bool allowParallel,
                            size_t& consumed, size_t& active,
                            bool& stopped);
    uint64_t megaScalarBatchCalls_ = 0;
    uint64_t megaScalarBatchThreads_ = 0;
    uint64_t megaSingleFastCalls_ = 0;
    uint64_t megaRepeatBurstCalls_ = 0;
    uint64_t megaRepeatBurstTurns_ = 0;
    uint64_t megaMultiBurstCalls_ = 0;
    uint64_t megaMultiBurstTurns_ = 0;
    struct ThreadCleanupProfile {
        uint64_t compactionCalls = 0;
        uint64_t scannedSlots = 0;
        uint64_t removedThreads = 0;
        uint64_t relocatedThreads = 0;
        uint64_t compactionNs = 0;
        uint64_t retirementCalls = 0;
        uint64_t retirementNs = 0;
        uint64_t mapEraseHits = 0;
        uint64_t mapSizeZero = 0;
        uint64_t mapSizeOne = 0;
        uint64_t mapSizeTwo = 0;
        uint64_t mapSizeThreeToFour = 0;
        uint64_t mapSizeFivePlus = 0;
        uint64_t sampledRemovals = 0;
        uint64_t sampledMapNs = 0;
        uint64_t sampledReleaseNs = 0;
        uint64_t sampledAppendNs = 0;
    };
    ThreadCleanupProfile cleanupProfile_;
    // Nested interpreter statements can be compiled independently of the
    // event hat while the interpreter retains exact loop/procedure/yield
    // frames. No native JIT backend uses this cache.
    std::unique_ptr<wasm::NestedJitCache> nestedJit_;
    bool nestedWarpOnly_ = false;
    std::unique_ptr<WarpClockWatchdog> warpWatchdog_;
    const AccessSet* parallelAccessFor(Thread& t) const;
    std::unique_ptr<WorkerPool> parPool_;
    std::vector<Thread*> parBatch_;
    std::vector<const AccessSet*> parSets_;
    std::vector<Fiber*> parFibers_;
    ParallelStats parStats_;
    int depGraphSeq_ = 0;
    uint64_t eventSkippedPasses_ = 0;
    uint64_t eventWakeups_ = 0;
    // Opt-in sparse passes. Slots are valid only while the Runtime mutation
    // epoch and list length match; public status/list edits are unsupported.
    std::vector<size_t> readySlots_;
    uint64_t readySlotsEpoch_ = UINT64_MAX;
    uint64_t readySlotsStructureEpoch_ = UINT64_MAX;
    size_t readySlotsLength_ = 0;
    // Pure native event waits can be temporarily omitted from readySlots_.
    // Their identities are never erased from Runtime::threads. Every new
    // Runtime::step frame reconstructs the index, even if nobody notified.
    std::vector<size_t> waitSleepCandidates_;
    uint64_t waitReadyLastFrame_ = UINT64_MAX;
    uint64_t waitReadyPassSerial_ = 0;
    // True only when a native event-wait slot is currently omitted. Keep
    // Promise-only and pure non-wait workloads on the original fast path.
    bool hasDeferredWaiters_ = false;
    WaitReadyStats waitReadyStats_;
    std::unordered_map<const Block*, bool> idleSoundPollCache_;
    bool idleSoundPollFor(const Thread& thread);
};

} // namespace xyo
