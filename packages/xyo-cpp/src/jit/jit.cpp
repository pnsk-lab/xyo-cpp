// Backend-neutral JIT scheduler and compiled-script cache.
#include "jit.hpp"
#include "compile_telemetry.hpp"
#include "backend.hpp"
#include "mega_yield_source.hpp"
#include "aot_emit.hpp"
#include "aot_lazy_cache.hpp"
#include "aot_meta_view.hpp"
#include "../engine/mega_preset.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>
#include "../core/gc.hpp"
#include "../core/aot_malloc_diag.hpp"
#include "../core/json.hpp"
#include "../core/sstr.hpp"
#include "../engine/runtime.hpp"
#include "../engine/sequencer.hpp"
#include "../engine/thread.hpp"
#include "../engine/numeric_thread.hpp"
#include "../ir/scratch_pipeline.hpp"
#include "../model/blocks.hpp"
#include "../model/target.hpp"
#include "../blocks/pen_api.hpp"
#include "../wasm/full_aot.hpp"
namespace xyo {

namespace {
/// AOT メタの hex 文字列（UTF-16 生バイト）をデコードする。
std::string hexDecode(std::string_view h) {
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(h.size() / 2);
    for (size_t i = 0; i + 1 < h.size(); i += 2) {
        const int a = nib(h[i]);
        const int b = nib(h[i + 1]);
        if (a < 0 || b < 0) return {};
        out.push_back(char((a << 4) | b));
    }
    return out;
}
} // namespace

/// runtime_helpers.cpp の ASCII 1 文字キャッシュ（AOT slot 束縛用）。
extern "C" SStr* const* xyo_ascii_cache();


struct JitEngine::Impl {
    std::unique_ptr<JitBackend> backend;
    std::deque<std::string> aotStrings;
    std::vector<void**> aotSlots;
    std::vector<std::unique_ptr<AotLazyCachedSlot>> aotLazyCachedSlots;
    std::vector<std::unique_ptr<gpu::ParallelLoop>> aotGpuProgs;

    // Caller-thread diagnostic only. No counters or timers on the default path.
    const bool aotWorkerDiag = [] {
        const char* setting = std::getenv("XYO_AOT_WORKER_DIAG");
        return setting && setting[0] == '1';
    }();
    uint64_t prewarmCalls = 0;
    uint64_t prewarmSlotVisits = 0;
    uint64_t prewarmFreshSlots = 0;
    uint64_t prewarmCachedCreated = 0;
    uint64_t prewarmFailed = 0;
    uint64_t prewarmTimeNs = 0;

    struct Work {
        const void* top = nullptr;
        uint64_t generation = 0;
        std::unique_ptr<PendingJitCompilation> task;
    };
    struct Result {
        const void* top = nullptr;
        uint64_t generation = 0;
        std::unique_ptr<CompiledScript> code;
    };
    std::mutex mutex;
    std::condition_variable available;
    std::deque<Work> waiting;
    std::deque<Result> completed;
    std::thread worker;
    bool stopping = false;
    JitCompileTelemetry telemetry;

    void enqueue(Work work) {
        {
            std::lock_guard lock(mutex);
            waiting.push_back(std::move(work));
            if (!worker.joinable())
                worker = std::thread([this] { runWorker(); });
        }
        available.notify_one();
    }
    void runWorker() {
        for (;;) {
            Work work;
            {
                std::unique_lock lock(mutex);
                available.wait(lock, [&] { return stopping || !waiting.empty(); });
                if (stopping) return;
                work = std::move(waiting.front());
                waiting.pop_front();
            }
            const auto started = JitCompileTelemetry::Clock::now();
            std::unique_ptr<CompiledScript> code = work.task->finish();
            if (JitCompileTelemetry::enabled())
                telemetry.asyncFinish.record(bool(code), started);
            work.task.reset();
            {
                std::lock_guard lock(mutex);
                completed.push_back({
                    work.top, work.generation, std::move(code)});
            }
        }
    }
    void stopWorker() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
            waiting.clear();
        }
        available.notify_all();
        if (worker.joinable()) worker.join();
    }
    ~Impl() {
        stopWorker();
        telemetry.report();
    }
};

JitEngine::JitEngine() : impl_(std::make_unique<Impl>()) {
    impl_->backend = createJitBackend();
}

namespace {

/// HotSpot のしきい値（環境変数で調整可能）。
struct HotParams {
    uint64_t invocations = 3;    // 呼び出し回数で JIT
    uint64_t blocks = 4096;      // 解釈実行したブロック数で JIT
    uint64_t size = 5000;        // 到達可能ブロック数がこれ以上なら初回 JIT
    bool loopCompile = true;     // ループを含むスクリプトは初回 JIT
    bool stats = false;          // 終了時にホットネス表を出力

    static uint64_t envU64(const char* n, uint64_t d) {
        const char* e = std::getenv(n);
        if (!e || !*e) return d;
        return std::strtoull(e, nullptr, 10);
    }
    static bool envOn(const char* n, bool d) {
        const char* e = std::getenv(n);
        if (!e) return d;
        return !(e[0] == '0' || e[0] == 'n' || e[0] == 'N' ||
                 e[0] == 'f' || e[0] == 'F');
    }
    HotParams() {
        invocations = envU64("XYO_HOT_INVOCATIONS", invocations);
        blocks = envU64("XYO_HOT_BLOCKS", blocks);
        size = envU64("XYO_HOT_SIZE", size);
        loopCompile = envOn("XYO_HOT_LOOP", loopCompile);
        stats = envOn("XYO_HOT_STATS", stats);
    }
};
const HotParams& hotParams() { static HotParams p; return p; }

} // namespace

JitEngine::~JitEngine() {
    if (hotParams().stats && !profiles_.empty()) {
        struct Row {
            uint64_t inv, blocks;
            const std::string* id;
            bool jit, lazy, aot, loop;
        };
        std::vector<Row> rows;
        rows.reserve(profiles_.size());
        for (auto& [top, p] : profiles_) {
            auto cit = cache_.find(top);
            bool jit = false;
            bool aot = false;
            if (cit != cache_.end()) {
                aot = cit->second.aot;
                jit = cit->second.code != nullptr;
            }
            const bool lazy = jit && cit->second.code->lazy;
            rows.push_back({p.invocations, p.interpBlocks, &p.id,
                            jit, lazy, aot, p.hasLoop == 2});
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            return a.inv > b.inv ||
                   (a.inv == b.inv && a.blocks > b.blocks);
        });
        std::fprintf(stderr,
                     "[hot] %-32s %8s %10s %5s %5s %4s %s\n",
                     "script", "inv", "interp", "jit", "lazy", "aot", "loop");
        for (const Row& r : rows)
            std::fprintf(stderr, "[hot] %-32s %8llu %10llu %5s %5s %4d %d\n",
                         r.id ? r.id->c_str() : "?",
                         (unsigned long long)r.inv,
                         (unsigned long long)r.blocks,
                         r.jit ? "yes" : "-", r.lazy ? "yes" : "-",
                         int(r.aot), int(r.loop));
    }
    if (impl_ && impl_->aotWorkerDiag && !impl_->aotLazyCachedSlots.empty()) {
        size_t resolved = 0;
        for (const auto& slot : impl_->aotLazyCachedSlots)
            resolved += slot->resolved.load(std::memory_order_acquire) != nullptr;
        std::fprintf(stderr,
            "[aot-worker-diag] descriptors=%zu resolved_total=%zu "
            "prewarm_calls=%llu slot_visits=%llu fresh_slots=%llu "
            "created_cache=%llu failed=%llu prewarm_us=%.3f\n",
            impl_->aotLazyCachedSlots.size(), resolved,
            static_cast<unsigned long long>(impl_->prewarmCalls),
            static_cast<unsigned long long>(impl_->prewarmSlotVisits),
            static_cast<unsigned long long>(impl_->prewarmFreshSlots),
            static_cast<unsigned long long>(impl_->prewarmCachedCreated),
            static_cast<unsigned long long>(impl_->prewarmFailed),
            double(impl_->prewarmTimeNs) / 1000.0);
    }
    if (impl_) {
        // First join background compilation so it cannot publish into the
        // engine while caches are being destroyed. Keep the backend and AOT
        // slot owners alive until *after* ScriptEntry / NumericJitCode
        // destruction: impl_ is the first member and therefore naturally
        // the last member destroyed. Resetting it here reversed that order.
        impl_->stopWorker();
        Gc::get().removeRootProvider(impl_.get());
    }
}

bool JitEngine::ok() const { return impl_ && impl_->backend && impl_->backend->ok(); }

uint8_t JitEngine::scanScriptLoop(Blocks& blocks, const Block* top,
                                  uint32_t* nodes) {
    if (nodes) *nodes = 0;
    if (!top) return 1;
    static const std::unordered_set<std::string> kLoops = {
        "control_forever", "control_repeat", "control_repeat_until",
        "control_while", "control_for_each",
    };
    std::unordered_set<const Block*> seen;
    std::vector<const Block*> work;
    auto push = [&](const Block* b) {
        if (b && seen.insert(b).second) work.push_back(b);
    };
    push(top);
    size_t guard = 0;
    while (!work.empty()) {
        // 走査不能な巨大グラフはループ扱い（= 初回 JIT）で安全側に倒す
        if (++guard > 200000) {
            if (nodes) *nodes = 200001;
            return 2;
        }
        const Block* b = work.back();
        work.pop_back();
        if (kLoops.count(b->opcode)) return 2;
        if (!b->next.empty()) push(blocks.getBlock(b->next));
        for (auto& kv : b->inputs.items) {
            const BlockInput& in = kv.second;
            if (!in.block.empty()) push(blocks.getBlock(in.block));
            if (!in.shadow.empty()) push(blocks.getBlock(in.shadow));
        }
        // 手続き呼び出しの本体も到達可能 — ホットループが手続き側に
        // あるスクリプトを取りこぼさない。
        if (b->opcode == "procedures_call" && b->mutation) {
            const std::string& pc = b->mutation->attr("proccode");
            if (!pc.empty()) {
                const std::string def = blocks.getProcedureDefinition(pc);
                if (!def.empty()) push(blocks.getBlock(def));
            }
        }
    }
    if (nodes) *nodes = uint32_t(guard);
    return 1;
}

/// スクリプトから到達可能な制御フローに潜在的無限ループ
/// （control_forever / control_while / control_repeat_until）があるか。
/// これらは 1 スレッドを長時間〜終了まで占有し得るため、async コンパイルの
/// 結果を実行中スレッドが採用する機会が無い（spawn 境界のみ昇格・OSR は
/// これらを対象外）。この形のスクリプトだけ同期コンパイルする価値がある。
/// 呼び出し先の手続きも辿る — トップレベルが手続き呼び出しだけでも、
/// 内部の制御ループがスレッドを占有し続ける（例: Linux RISC-V の
/// `0.Run Loop` は control_while、`0.Run Frame` は warp の while）。
bool JitEngine::scanScriptForever(Blocks& blocks, const Block* top) {
    if (!top) return false;
    static const std::unordered_set<std::string> kInf = {
        "control_forever", "control_while", "control_repeat_until",
    };
    // 1) 従来どおりトップレベルの制御フロー（手続き定義へは降りない）。
    {
        std::unordered_set<const Block*> seen;
        std::vector<const Block*> work;
        auto push = [&](const Block* b) {
            if (b && seen.insert(b).second) work.push_back(b);
        };
        push(top);
        size_t guard = 0;
        while (!work.empty()) {
            if (++guard > 200000) return true;  // 走査不能は安全側
            const Block* b = work.back();
            work.pop_back();
            if (kInf.count(b->opcode)) return true;
            if (!b->next.empty()) push(blocks.getBlock(b->next));
            for (auto& kv : b->inputs.items) {
                const BlockInput& in = kv.second;
                if (!in.block.empty()) push(blocks.getBlock(in.block));
                if (!in.shadow.empty()) push(blocks.getBlock(in.shadow));
            }
        }
    }
    // 2) 呼び出し先手続きも含めて到達可能な無限ループを探す。
    // control_forever/control_while は明示的に継続するループなので、
    // 手続き側でも 4096 ブロックまでのスクリプトを同期コンパイルする
    // （Linux RISC-V の 0.Run Loop は control_while で ~1900 ブロック）。
    // control_repeat_until は Unicode 変換やリスト走査など有限の helper
    // にもよく現れるため、小さいスクリプト（<=384 ブロック）だけを対象に
    // する。巨大な Tick スクリプト（Glue3D、1 万ブロック超）や 1000 ブロック
    // 級のゲームロジックを同期コンパイルして UI を秒単位で止めるのを避ける。
    constexpr size_t kSyncStrongLoopGraphLimit = 8192;
    constexpr size_t kSyncWeakLoopGraphLimit = 512;
    std::unordered_set<const Block*> seen;
    std::vector<const Block*> work;
    bool foundStrong = false;
    bool foundWeak = false;
    auto push = [&](const Block* b) {
        if (b && seen.insert(b).second) work.push_back(b);
    };
    push(top);
    while (!work.empty()) {
        if (seen.size() > kSyncStrongLoopGraphLimit) {
            if (std::getenv("XYO_JIT_SCAN_TRACE"))
                std::fprintf(stderr,
                             "[scan] top=%s limit=%zu seen=%zu strong=%d weak=%d\n",
                             top->id.c_str(), kSyncStrongLoopGraphLimit,
                             seen.size(), int(foundStrong), int(foundWeak));
            return false;
        }
        const Block* b = work.back();
        work.pop_back();
        if (b->opcode == "control_forever" ||
            b->opcode == "control_while")
            foundStrong = true;
        else if (b->opcode == "control_repeat_until")
            foundWeak = true;
        if (!b->next.empty()) push(blocks.getBlock(b->next));
        for (auto& kv : b->inputs.items) {
            const BlockInput& in = kv.second;
            if (!in.block.empty()) push(blocks.getBlock(in.block));
            if (!in.shadow.empty()) push(blocks.getBlock(in.shadow));
        }
        if (b->opcode == "procedures_call" && b->mutation) {
            const std::string& pc = b->mutation->attr("proccode");
            if (!pc.empty()) {
                const std::string def = blocks.getProcedureDefinition(pc);
                if (!def.empty()) push(blocks.getBlock(def));
            }
        }
    }
    if (std::getenv("XYO_JIT_SCAN_TRACE"))
        std::fprintf(stderr,
                     "[scan] top=%s seen=%zu strong=%d weak=%d\n",
                     top->id.c_str(), seen.size(), int(foundStrong),
                     int(foundWeak));
    return foundStrong ||
           (foundWeak && seen.size() <= kSyncWeakLoopGraphLimit);
}

bool JitEngine::decideCompile(Thread& thread, const Block* top) {
    const JitMode mode = jitMode();
    if (mode == JitMode::Off || !top) return false;

    auto it = cache_.find(top);
    if (it != cache_.end() && it->second.code) return true;  // 既に JIT/AOT
    if (failed_.count(top)) return false;

    ScriptProfile& p = profiles_[top];
    if (p.id.empty()) p.id = thread.topBlock;
    ++p.invocations;

    if (mode == JitMode::Eager) return true;

    if (p.hasLoop == 0 && thread.blockContainer)
        p.hasLoop = scanScriptLoop(*thread.blockContainer, top,
                                   &p.nodeCount);

    // ループを含むスクリプトは単発でも長時間走り得る。
    // OSR は明示有効な top-level repeat/条件付きループのみに限定
    // されるため、それ以外は従来通り初回 JIT する
    // （XYO_HOT_LOOP=0 で無効化できる）。巨大な直線スクリプトも
    // 解釈のまま一度だけ走らせると高くつくので同様に初回 JIT。
    const bool loopCompile = hotParams().loopCompile && p.hasLoop == 2;
    const bool large = p.nodeCount >= hotParams().size;
    const bool hot = p.invocations >= hotParams().invocations ||
                     p.interpBlocks >= hotParams().blocks;
    if (!loopCompile && !large && !hot) return false;

    if (std::getenv("XYO_JIT_VERBOSE"))
        std::fprintf(stderr,
                     "xyo-jit: hot %s (%s) inv=%llu blocks=%llu loop=%d\n",
                     thread.topBlock.c_str(), top->opcode.c_str(),
                     (unsigned long long)p.invocations,
                     (unsigned long long)p.interpBlocks,
                     int(p.hasLoop == 2));
    return true;
}

std::shared_ptr<wasm::HotCode> JitEngine::compileWarpProcedure(
    Thread& thread, Runtime& runtime, Blocks& blocks,
    const std::string& proccode) {
#if !defined(__EMSCRIPTEN__)
    (void)thread; (void)runtime; (void)blocks; (void)proccode;
    return {};
#else
    static const bool enabled = [] {
        const char* e = std::getenv("XYO_NATIVE_WASM_PROC");
        return !e || e[0] != '0';
    }();
    if (!enabled || proccode.empty() || !impl_ || !impl_->backend)
        return {};
    static const uint64_t warmup = [] {
        const char* e = std::getenv("XYO_NATIVE_WASM_PROC_WARMUP");
        if (!e || !*e) return uint64_t(1);
        return std::max<uint64_t>(1, std::strtoull(e, nullptr, 10));
    }();
    const auto key = std::make_pair(
        static_cast<const void*>(&blocks), proccode);
    // compileProcedure enters the JS/WebAssembly host bridge synchronously.
    // Unlike the ordinary script cache, procedure compilation is triggered
    // from whichever scheduler thread reaches the call, so serialize both the
    // cache and module instantiation.
    std::lock_guard<std::mutex> procedureLock(procedureMutex_);
    auto& entry = procedureCache_[key];
    const uint64_t revision = blocks.revision();
    if (entry.revision != revision) {
        entry = ProcedureEntry{};
        entry.revision = revision;
    }
    ++entry.visits;
    if (entry.failed) return {};
    if (!entry.attempted) {
        if (entry.visits < warmup) return {};
        entry.attempted = true;
        entry.code = impl_->backend->compileProcedure(
            thread, runtime, blocks, proccode, ++scriptCounter_);
        if (!entry.code) {
            entry.failed = true;
            return {};
        }
    }
    return entry.code;
#endif
}

void JitEngine::noteInterpBlocks(const void* top, uint64_t blocks) {
    if (!top || !blocks) return;
    profiles_[top].interpBlocks += blocks;
}

bool JitEngine::scriptStats(const void* top, ScriptStats* out) const {
    if (!top || !out) return false;
    auto pit = profiles_.find(top);
    auto cit = cache_.find(top);
    if (pit == profiles_.end() && cit == cache_.end()) return false;
    out->invocations = pit != profiles_.end() ? pit->second.invocations : 0;
    out->interpBlocks = pit != profiles_.end() ? pit->second.interpBlocks : 0;
    out->hasLoop = pit != profiles_.end() && pit->second.hasLoop == 2;
    if (cit != cache_.end()) {
        out->aot = cit->second.aot;
        out->compiled = cit->second.code != nullptr;
        out->lazy = cit->second.code && cit->second.code->lazy;
    }
    return true;
}


const CompiledScript* JitEngine::readyScript(
        const Block* top, const Blocks* source) const {
    if (!top) return nullptr;
    auto it = cache_.find(top);
    if (it == cache_.end() || !it->second.code) return nullptr;
    const CompiledScript* code = it->second.code.get();
    if (code->aotSourceRevision &&
        (!source || code->aotSourceBlocks != source ||
         source->revision() != code->aotSourceRevision))
        return nullptr; // never dereference an owner removed by the editor
    return code;
}

void JitEngine::prefetchWarpBroadcasts(Runtime& runtime) {
    // Unlike startup holdback, prefetch never postpones an observable
    // Scratch thread. The worker only compiles immutable, already captured
    // source. Opt-in pending cross-project performance verification.
    const char* flag = std::getenv("XYO_JIT_ASYNC_PREFETCH");
    if (!flag || (flag[0] != '1' && flag[0] != '2') ||
        jitMode() != JitMode::HotSpot || !runtime.renderer || !ok() ||
        jitLazyMode() == JitLazyMode::On)
        return;
    // 1: enqueue on the worker (fully interactive).
    // 2: compile the single highest-scoring receiver before starting any
    // Scratch scripts (a bounded *blocking* startup experiment).
    const bool synchronous = flag[0] == '2';
    const char* asyncFlag = std::getenv("XYO_JIT_ASYNC");
    if (asyncFlag && asyncFlag[0] == '0') return;

    struct Candidate {
        Target* target;
        const Block* top;
        std::string id;
        unsigned score;
    };
    std::vector<Candidate> candidates;

    // A one-shot, manually bounded scan. No walking dynamic reporters or
    // executing procedures, and no recursion into procedure call graphs.
    // We only prefetch scripts with an explicit warp procedure containing
    // BOTH a counted loop and a list mutation. A prime example is a CPU
    // emulator that initializes an entire list-backed RAM image.
    for (Target* target : runtime.targets) {
        if (!target || !target->blocks) continue;
        Blocks* blocks = target->blocks;
        for (const auto& script :
             blocks->getRuntimeScripts("event_whenbroadcastreceived")) {
            const Block* top = script.block;
            if (!top || cache_.count(top) || compiling_.count(top) ||
                failed_.count(top))
                continue;
            unsigned score = 0;
            const Block* call = blocks->getBlock(top->next);
            for (size_t chain = 0; call && chain < 128;
                 ++chain, call = blocks->getBlock(call->next)) {
                if (call->opcode != "procedures_call" || !call->mutation)
                    continue;
                const std::string& name = call->mutation->attr("proccode");
                const Mutation* prototype =
                    blocks->getProcedurePrototype(name);
                if (!prototype || !prototype->warp()) continue;
                const std::string definition =
                    blocks->getProcedureDefinition(name);
                const Block* def = blocks->getBlock(definition);
                if (!def) continue;
                std::vector<std::string> pending{def->next};
                std::unordered_set<std::string> seen;
                unsigned loops = 0, lists = 0;
                while (!pending.empty() && seen.size() < 256) {
                    std::string id = std::move(pending.back());
                    pending.pop_back();
                    if (id.empty() || !seen.insert(id).second) continue;
                    const Block* node = blocks->getBlock(id);
                    if (!node) continue;
                    loops += (node->opcode == "control_repeat");
                    lists += (node->opcode == "data_replaceitemoflist" ||
                              node->opcode == "data_addtolist");
                    if (!node->next.empty())
                        pending.push_back(node->next);
                    for (const auto& [_, input] : node->inputs.items) {
                        if (!input.block.empty())
                            pending.push_back(input.block);
                        if (!input.shadow.empty())
                            pending.push_back(input.shadow);
                    }
                }
                if (loops && lists)
                    score += loops * 2 + lists;
            }
            if (score)
                candidates.push_back({target, top, script.blockId, score});
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(),
        [](const Candidate& a, const Candidate& b) {
            return a.score > b.score;
        });
    // Cap CPU and memory footprint. Other scripts retain normal JIT policy.
    size_t queued = 0;
    for (const Candidate& candidate : candidates) {
        if (queued == (synchronous ? 1u : 2u) ||
            compiling_.size() >= 32) break;
        if (cache_.count(candidate.top) ||
            compiling_.count(candidate.top)) continue;
        Thread temporary(candidate.id);
        temporary.target = candidate.target;
        temporary.blockContainer = candidate.target->blocks;
        temporary.topBlockPtr = candidate.top;
        const auto started = std::chrono::steady_clock::now();
        auto task = impl_->backend->prepareAsync(
            temporary, runtime, candidate.top, scriptCounter_++);
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.asyncPrepare.record(bool(task), started);
        if (task) {
            if (synchronous) {
                // The prepared task contains a private ThreadSafeModule.
                // finish() runs only on the runtime thread in this mode.
                // Publish before greenFlag launches any Scratch thread:
                // no active Fiber, local argument or effect can be replayed.
                const auto finishStarted = JitCompileTelemetry::Clock::now();
                auto code = task->finish();
                if (JitCompileTelemetry::enabled())
                    impl_->telemetry.asyncFinish.record(bool(code), finishStarted);
                if (code) {
                    cache_[candidate.top].code = std::move(code);
                    ++queued;
                }
            } else {
                compiling_.insert(candidate.top);
                impl_->enqueue({candidate.top, asyncGeneration_,
                                std::move(task)});
                ++queued;
            }
            if (std::getenv("XYO_JIT_ASYNC_PREFETCH_LOG")) {
                const auto took = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - started).count();
                std::fprintf(stderr,
                    "[jit-prefetch] %s script=%s score=%u time=%.3fms\n",
                    synchronous ? "compiled" : "queued",
                    candidate.id.c_str(), candidate.score, took);
            }
        }
    }
}

void JitEngine::pollAsync() {
    if (!impl_) return;
    std::deque<Impl::Result> completed;
    {
        std::lock_guard lock(impl_->mutex);
        completed.swap(impl_->completed);
    }
    for (auto& item : completed) {
        // Never publish an object compiled for an invalidated block graph.
        if (item.generation != asyncGeneration_) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.asyncStaleDiscarded.fetch_add(
                    1, std::memory_order_relaxed);
            continue;
        }
        compiling_.erase(item.top);
        if (!item.code) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.asyncFailed.fetch_add(
                    1, std::memory_order_relaxed);
            failed_.insert(item.top);
            continue;
        }
        const auto it = profiles_.find(item.top);
        item.code->shortSync =
            !item.code->mayYield && !item.code->mainThread &&
            it != profiles_.end() && it->second.hasLoop == 1 &&
            it->second.nodeCount > 0 && it->second.nodeCount <= 8;
        cache_[item.top].code = std::move(item.code);
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.asyncPublished.fetch_add(
                1, std::memory_order_relaxed);
        if (std::getenv("XYO_JIT_ASYNC_TIMING"))
            std::fprintf(stderr, "[jit-async] published %p\n", item.top);
    }
}

bool JitEngine::tryAttachNumeric(Thread& thread, const Block* top) {
    // Explicit experimentation flag. Avoid an additional source scan,
    // compilation, or code-cache lookup on the default JIT hot path.
    static const bool enabled = [] {
        const char* env = std::getenv("XYO_JIT_COMMON_CFG");
        return env && env[0] == '1' && env[1] == '\0';
    }();
    if (!enabled || (thread.target && thread.target->runtime &&
                     thread.target->runtime->blockCountEnabled) ||
        !ok() || !top || !thread.target ||
        !thread.blockContainer || thread.isCompiled ||
        thread.interpreterStarted || thread.numericSession ||
        thread.stackClick || thread.updateMonitor)
        return false;

    const auto* key = static_cast<const void*>(top);
    // An explicitly loaded native AOT artifact takes precedence over the
    // experimental source-to-common-CFG route.
    const auto existing = cache_.find(key);
    if (existing != cache_.end() && existing->second.aot)
        return false;
    auto cached = numericCache_.find(key);
    if (cached == numericCache_.end()) {
        if (numericRejected_.count(key)) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.noteRefusal(JitRefusalReason::NumericRejectedCached);
            return false;
        }
        const ir::ScratchCompilationUnit source =
            ir::ScratchCompilationUnit::capture(*thread.blockContainer, top);
        if (!source.valid()) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.noteRefusal(JitRefusalReason::NumericSourceInvalid);
            numericRejected_.insert(key);
            return false;
        }
        auto lowered = ir::lowerNumericF64Script(
            source, ir::NumericF64LoweringOptions{false, true});
        if (!lowered || !lowered->requiresLoopScheduler ||
            lowered->executable.yieldBoundaries.empty() ||
            lowered->executable.yieldBoundaries.size() > 16) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.noteRefusal(!lowered
                    ? JitRefusalReason::NumericNotLowered
                    : JitRefusalReason::NumericLoopShape);
            if (std::getenv("XYO_JIT_VERBOSE"))
                std::fprintf(stderr, "xyo-common-cfg: source rejected script=%s valid=%d lowered=%d\n",
                    top->id.c_str(), int(source.valid()), int(bool(lowered)));
            numericRejected_.insert(key);
            return false;
        }
        auto kernel = std::make_shared<const ir::ScratchNumericKernel>(
            std::move(*lowered));
        if (!ir::NumericThreadSession::safeToAttach(thread, *kernel)) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.noteRefusal(JitRefusalReason::NumericSlotGuard);
            if (std::getenv("XYO_JIT_VERBOSE"))
                std::fprintf(stderr, "xyo-common-cfg: slot guard rejected script=%s\n", top->id.c_str());
            // A failing variable-type guard may be target-specific: do not
            // poison the shared Blocks cache for its other clones.
            return false;
        }
        auto code = impl_->backend->compileNumeric(
            kernel, scriptCounter_++);
        if (!code || !code->run) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.noteRefusal(JitRefusalReason::NumericBackendFailure);
            if (std::getenv("XYO_JIT_VERBOSE"))
                std::fprintf(stderr, "xyo-common-cfg: backend rejected script=%s\n", top->id.c_str());
            numericRejected_.insert(key);
            return false;
        }
        cached = numericCache_.emplace(key, std::move(code)).first;
    }
    // Each Scratch thread owns a separate continuation frame. The runner
    // points into backend-owned executable code (same contract as normal JIT).
    const bool attached = ir::attachNumericThread(
        thread, cached->second->kernel, cached->second->run, false);
    if (!attached && JitCompileTelemetry::enabled())
        impl_->telemetry.noteRefusal(JitRefusalReason::NumericAttachFailure);
    return attached;
}

void JitEngine::installMegaDispatch(Runtime& runtime) {
    static const bool syncEnabled = [] {
        const char* flag = std::getenv("XYO_JIT_MEGA_BATCH");
        return flag && flag[0] == '1';
    }();
    static const bool yieldEnabled = [] {
        const char* flag = std::getenv("XYO_JIT_MEGA_BATCH_YIELD");
        return flag && flag[0] == '1';
    }();
    static const bool singleSender = [] {
        const char* flag = std::getenv("XYO_JIT_MEGA_SINGLE_SENDER");
        return flag && flag[0] == '1' && flag[1] == '\0';
    }();
    if ((!syncEnabled && !yieldEnabled)) return;
    // Explain why the one-switch preset silently does nothing. Only the
    // preset is diagnosed; individual flags stay quiet for tests/benches.
    const auto unavailable = [](const char* reason) {
        if (!megaPresetRequested()) return;
        static bool warned = false;
        if (warned) return;
        warned = true;
        std::fprintf(stderr, "[mega] disabled: %s\n", reason);
    };
    if (!ok() || jitMode() != JitMode::Eager) {
        unavailable("Mega requires the Eager LLVM tier");
        return;
    }
    if (runtime.renderer) {
        unavailable("renderer attached (Mega runs headless only)");
        return;
    }
    if (runtime.blockCountEnabled) {
        unavailable("exact block counting is active");
        return;
    }

    // These groups contain separate, ordered Scratch Thread identities.
    // The first kind executes one complete native script per selection.
    // The second kind executes ONE repeat body per selection, saving the
    // remaining count and next switch PC in each owning Thread.
    std::unordered_map<Target*, std::vector<Thread*>> syncGroups;
    std::unordered_map<Target*, std::vector<Thread*>> yieldGroups;
    static const bool groupTrace = [] {
        const char* trace = std::getenv("XYO_JIT_MEGA_BATCH_TRACE");
        return trace && trace[0] == '1';
    }();
    const auto skip = [&](Thread* thread, const char* reason) {
        if (groupTrace)
            std::fprintf(stderr, "[mega-skip] thread=%s reason=%s\n",
                         thread && thread->topBlock.c_str()
                             ? thread->topBlock.c_str() : "?",
                         reason);
    };
    for (Thread* thread : runtime.threads) {
        if (!thread || !thread->target || !thread->blockContainer ||
            !thread->isCompiled || thread->stackClick ||
            thread->updateMonitor || thread->interpreterStarted ||
            thread->fiber || thread->jitCtx || thread->megaDispatch ||
            thread->osrActive || thread->nestedOsrActive) {
            skip(thread, "not-a-compiled-idle-thread");
            continue;
        }
        const auto* compiled =
            static_cast<const CompiledScript*>(thread->compiled);
        if (!compiled || !compiled->entry ||
            compiled->mainThread || compiled->wasm ||
            compiled->coroResume || compiled->aotSourceRevision) {
            skip(thread, "not-a-plain-entry");
            continue;
        }
        const Block* top =
            thread->blockContainer->getBlock(thread->topBlock);
        if (!top || top->opcode != "event_whenflagclicked") {
            skip(thread, "not-a-green-flag-hat");
            continue;
        }
        // The source-proven yield dispatcher does not invoke the old
        // script's separate procedure symbols at all. Thus an otherwise
        // valid, tail-only procedure may be represented by a single
        // stackless continuation even when the ordinary JIT compiled
        // additional procedure functions.
        // A script that never suspends belongs to the synchronous batch,
        // even when it contains custom blocks: the batch compiler now fuses
        // each reachable procedure graph. Only genuinely yielding scripts
        // need the source-certified continuation proof.
        if (syncEnabled && (!compiled->mayYield ||
                            compiled->cooperativeOnly)) {
            syncGroups[thread->target].push_back(thread);
            continue;
        }
        if (groupTrace)
            std::fprintf(stderr, "[mega-skip] thread=%s reason=%s\n",
                         thread->topBlock.c_str(),
                         syncEnabled ? "may-yield (sync group)" :
                                       "sync batch disabled");
        if (yieldEnabled && (compiled->mayYield ||
                             !compiled->procedures.empty())) {
            mega_yield::Source proof;
            if (mega_yield::prove(*thread->blockContainer, *top, proof) &&
                (proof.hasBenchRound ||
                 thread->target->lookupVariableById(proof.variableId)) &&
                (!proof.hasBenchRound ||
                 (thread->target->lookupVariableById(proof.benchRound.milliseconds.id) &&
                  thread->target->lookupVariableById(proof.benchRound.endTime.id) &&
                  thread->target->lookupVariableById(proof.benchRound.startTime.id) &&
                  thread->target->lookupVariableById(proof.benchRound.round.id) &&
                  thread->target->lookupVariableById(proof.benchRound.total.id) &&
                  thread->target->lookupVariableById(proof.benchRound.count.id) &&
                  thread->target->lookupVariableById(proof.benchRound.chunks.id) &&
                  thread->target->lookupVariableById(proof.benchRound.bestRate.id))) &&
                std::all_of(proof.beginSets.begin(), proof.beginSets.end(),
                    [&](const auto& set) {
                        return thread->target->lookupVariableById(
                            set.variableId) != nullptr;
                    }) &&
                (!proof.hasSecondChange ||
                 thread->target->lookupVariableById(
                     proof.secondVariableId)) &&
                (proof.kind != mega_yield::Source::Kind::BroadcastUntil ||
                 proof.untilClockReporter ||
                 thread->target->lookupVariableById(
                     proof.conditionVariableId)) &&
                (!proof.untilCompareVariable ||
                 thread->target->lookupVariableById(
                     proof.untilOtherVariableId)) &&
                (!proof.untilClockElapsedMs ||
                 thread->target->lookupVariableById(
                     proof.untilStartVariableId)) &&
                (!proof.hasBenchEnd ||
                 (thread->target->lookupVariableById("output") &&
                  thread->target->lookupVariableById("output")->type ==
                      Variable::kListType)) &&
                (!proof.hasOuterUntil ||
                 (thread->target->lookupVariableById(
                      proof.outerFirstSet.variableId) &&
                  thread->target->lookupVariableById(
                      proof.outerSecondSet.variableId) &&
                  (proof.hasOuterFinalSet
                      ? (thread->target->lookupVariableById(
                             proof.outerFinalSet.variableId) &&
                         thread->target->lookupVariableById(
                             proof.outerFinalSet.readVariableId))
                      : (thread->target->lookupVariableById(
                            proof.outerSuffix.variableId) != nullptr)))) &&
                (!proof.hasInnerAfterSets ||
                 (thread->target->lookupVariableById(
                      proof.innerAfterFirstSet.variableId) &&
                  thread->target->lookupVariableById(
                      proof.innerAfterSecondSet.variableId) &&
                  (!proof.innerAfterFirstSet.readVariable ||
                   thread->target->lookupVariableById(
                       proof.innerAfterFirstSet.readVariableId)) &&
                  (!proof.innerAfterSecondSet.readVariable ||
                   thread->target->lookupVariableById(
                       proof.innerAfterSecondSet.readVariableId)))) &&
                (!proof.hasConditional ||
                 ((!proof.hasElseBranch ||
                   thread->target->lookupVariableById(
                       proof.elseVariableId)) &&
                  thread->target->lookupVariableById(
                      proof.conditionVariableId) &&
                  (!proof.hasThenSecondChange ||
                   thread->target->lookupVariableById(
                       proof.thenSecondVariableId)) &&
                  (!proof.hasElseSecondChange ||
                   thread->target->lookupVariableById(
                       proof.elseSecondVariableId)))) &&
                std::all_of(proof.returnSuffixes.begin(),
                            proof.returnSuffixes.end(),
                    [&](const auto& suffix) {
                        return thread->target->lookupVariableById(
                            suffix.variableId) != nullptr;
                    })) {
                yieldGroups[thread->target].push_back(thread);
                continue;
            }
        }
    }
    const auto install = [&](std::vector<Thread*>& group, bool suspending) {
        if (group.empty() || group.size() > 8 ||
            (group.size() == 1 && (!suspending || !singleSender))) return;
        if (group.size() == 1) {
            // This beta is specifically the lone BROADCAST SENDER. A
            // one-Thread numeric repeat already has existing JIT/OSR
            // scheduling and, in shared-target fixtures, deliberately
            // participates in the native Fiber conflict chain. Do not
            // silently replace those scripts when enabling this flag:
            // otherwise tests requiring the Fiber chain lose their
            // execution route despite identical variable results.
            Thread* sender = group.front();
            const Block* top = sender && sender->blockContainer
                ? sender->blockContainer->getBlock(sender->topBlock)
                : nullptr;
            mega_yield::Source proof;
            if (!top || !mega_yield::prove(*sender->blockContainer,
                                          *top, proof) ||
                (proof.kind != mega_yield::Source::Kind::BroadcastWait &&
                 proof.kind != mega_yield::Source::Kind::BroadcastRepeat &&
                 proof.kind != mega_yield::Source::Kind::BroadcastUntil))
                return;
        }
        Blocks* source = group.front()->blockContainer;
        const uint64_t revision = source->revision();
        std::vector<std::string> topIds;
        topIds.reserve(group.size());
        for (Thread* thread : group) topIds.push_back(thread->topBlock);
        std::shared_ptr<MegaDispatchCode> code;
        for (const auto& cached : megaBatchCache_) {
            if (cached.source == source &&
                cached.revision == revision &&
                cached.topIds == topIds &&
                ((suspending && cached.code->yieldEntry) ||
                 (!suspending && cached.code->entry))) {
                code = cached.code;
                break;
            }
        }
        const bool cacheHit = static_cast<bool>(code);
        if (!code) {
            code = suspending
                ? impl_->backend->compileMegaYieldBatch(
                    group, runtime, scriptCounter_++)
                : impl_->backend->compileMegaDispatch(
                    group, runtime, scriptCounter_++);
            if (code)
                megaBatchCache_.push_back({
                    source, revision, std::move(topIds), code});
        }
        if (!code || !(suspending ? bool(code->yieldEntry) : bool(code->entry)) ||
            code->entries != group.size()) return;
        bool current = true;
        for (Thread* thread : group)
            current &= thread->blockContainer == code->sourceBlocks &&
                       thread->blockContainer &&
                       thread->blockContainer->revision() ==
                           code->sourceRevision;
        if (!current) return;
        for (size_t i = 0; i < group.size(); ++i) {
            group[i]->megaDispatch = code;
            group[i]->megaPc = uint32_t(suspending ? 2*i : i);
            group[i]->megaRemaining = 0;
            group[i]->megaReturnDepth = 0;
            group[i]->megaScalarBindingsReady = false;
            group[i]->megaScalarBindings.fill(nullptr);
            group[i]->megaBroadcastPending = false;
            group[i]->megaJoinRefs.clear();
        }
        if (const char* trace = std::getenv("XYO_JIT_MEGA_BATCH_TRACE");
            trace && trace[0] == '1')
            std::fprintf(stderr,
                "[mega-batch] installed=%zu kind=%s target=%s "
                "revision=%llu cache=%s\n",
                group.size(), suspending ? "yield" : "sync",
                group.front()->target->id.c_str(),
                static_cast<unsigned long long>(code->sourceRevision),
                cacheHit ? "hit" : "miss");
    };
    if (const char* trace = std::getenv("XYO_JIT_MEGA_BATCH_TRACE");
        trace && trace[0] == '1')
        std::fprintf(stderr,
            "[mega-groups] live=%zu sync_groups=%zu yield_groups=%zu\n",
            runtime.threads.size(), syncGroups.size(), yieldGroups.size());
    for (auto& [target, group] : syncGroups) {
        (void)target;
        install(group, false);
    }
    for (auto& [target, group] : yieldGroups) {
        (void)target;
        install(group, true);
    }
}

// Opt-in Mega-Yield for the EXACT set of receivers produced by an actual
// broadcast-and-wait. Do not scan all live threads or start any new hats:
// Runtime owns receiver identity/restart, and the sender's original join
// vector remains authoritative throughout the nested wait.
void JitEngine::installMegaBroadcastReceivers(
    Runtime& runtime, const std::vector<Thread*>& started) {
    static const bool enabled = [] {
        const char* yield = std::getenv("XYO_JIT_MEGA_BATCH_YIELD");
        const char* receivers = std::getenv("XYO_JIT_MEGA_BCAST_RECEIVERS");
        return yield && yield[0] == '1' &&
               receivers && receivers[0] == '1';
    }();
    static const bool singleReceiver = [] {
        const char* flag = std::getenv("XYO_JIT_MEGA_SINGLE_RECEIVER");
        return flag && flag[0] == '1' && flag[1] == '\0';
    }();
    if (!enabled || started.empty() ||
        (started.size() == 1 && !singleReceiver) || !ok() ||
        jitMode() != JitMode::Eager || runtime.renderer ||
        runtime.blockCountEnabled || std::getenv("XYO_PROF") ||
        std::getenv("XYO_JIT_CALLFRAME")) return;
    if (started.size() == 1) {
        // A single synchronous recipient already uses a very short native
        // entry (no Fiber). Replacing it with an LLVM switch(pc) introduces
        // more bookkeeping and substantially regresses ScratchBench
        // sched_pingpong. Only a receiver which can suspend may benefit
        // from Thread-owned continuation state. Reject before hash/cache
        // lookup or any source-proof allocations on the hot scalar path.
        const Thread* only = started.front();
        if (!only || !only->isCompiled || !only->compiled) return;
        const auto* ordinary =
            static_cast<const CompiledScript*>(only->compiled);
        static const bool traceSingle = [] {
            const char* trace = std::getenv("XYO_JIT_MEGA_SINGLE_TRACE");
            return trace && trace[0] == '1';
        }();
        if (traceSingle) {
            static uint32_t observations = 0;
            if (observations++ < 6)
                std::fprintf(stderr,
                    "[mega-single-probe] hat=%s mayYield=%d short=%d "
                    "procedures=%zu\n", only->topBlock.c_str(),
                    int(ordinary->mayYield), int(ordinary->shortSync),
                    ordinary->procedures.size());
        }
        if (!ordinary->mayYield) return;
    }

    // Common case after the first broadcast: exactly the same ordered
    // receiver hats started again. Their already source-verified native
    // code is immutable for this Blocks revision. Avoid source traversal,
    // argument mutation parsing, variable lookups, grouping and allocation
    // on every repeated broadcast. Re-check each *fresh* Thread identity.
    if (started.size() <= 8) {
        Thread* first = started.front();
        if (first && first->target && first->blockContainer) {
            const Blocks* source = first->blockContainer;
            const auto revision = source->revision();
            for (const auto& cached : megaBatchCache_) {
                if (!cached.code || !cached.code->yieldEntry ||
                    cached.source != source || cached.revision != revision ||
                    cached.topIds.size() != started.size() ||
                    cached.code->entries != started.size()) continue;
                bool current = true;
                for (size_t i = 0; i < started.size(); ++i) {
                    Thread* thread = started[i];
                    if (!thread || !runtime.containsThread(thread) ||
                        !thread->target ||
                        thread->blockContainer != source ||
                        thread->topBlock != cached.topIds[i] ||
                        !thread->isCompiled || thread->interpreterStarted ||
                        thread->fiber || thread->jitCtx ||
                        thread->megaDispatch || thread->isKilled ||
                        thread->status == STATUS_DONE ||
                        thread->stackClick || thread->updateMonitor ||
                        thread->osrActive || thread->nestedOsrActive) {
                        current = false;
                        break;
                    }
                    const auto* compiled =
                        static_cast<const CompiledScript*>(thread->compiled);
                    if (!compiled || !compiled->entry ||
                        compiled->mainThread || compiled->wasm ||
                        compiled->coroResume || compiled->aotSourceRevision) {
                        current = false;
                        break;
                    }
                }
                if (!current || source->revision() != revision) continue;
                for (size_t i = 0; i < started.size(); ++i) {
                    Thread* thread = started[i];
                    thread->megaDispatch = cached.code;
                    thread->megaPc = uint32_t(2*i);
                    thread->megaRemaining = 0;
                    thread->megaReturnDepth = 0;
                    thread->megaScalarBindingsReady = false;
                    thread->megaScalarBindings.fill(nullptr);
                    thread->megaBroadcastPending = false;
                    thread->megaJoinRefs.clear();
                }
                if (const char* trace =
                        std::getenv("XYO_JIT_MEGA_BATCH_TRACE");
                    trace && trace[0] == '1')
                    std::fprintf(stderr,
                        "[mega-receivers] installed=%zu target=%s "
                        "revision=%llu cache=hit\n",
                        started.size(), first->target->id.c_str(),
                        static_cast<unsigned long long>(revision));
                return;
            }
        }
    }

    // Clones have different Target objects but share immutable Blocks.
    // The generated code resolves variables from each Thread's JitCtx,
    // so a single source-specialized entry is safe across clone targets.
    // ScratchBench fanwait: dozens of clones receive the SAME hat from
    // the SAME Blocks owner. After the first broadcast all 8-wide and
    // tail-width batches already exist in the ORC cache. Do not repeatedly
    // prove and hash every clone's identical AST on each later broadcast.
    if (started.size() > 8) {
        Thread* first = started.front();
        if (first && first->blockContainer && first->target) {
            const Blocks* source = first->blockContainer;
            const uint64_t revision = source->revision();
            const std::string& topId = first->topBlock;
            bool valid = true;
            for (Thread* thread : started) {
                if (!thread || !runtime.containsThread(thread) ||
                    !thread->target || thread->blockContainer != source ||
                    thread->topBlock != topId || !thread->isCompiled ||
                    thread->interpreterStarted || thread->fiber ||
                    thread->jitCtx || thread->megaDispatch ||
                    thread->isKilled || thread->status == STATUS_DONE ||
                    thread->stackClick || thread->updateMonitor ||
                    thread->osrActive || thread->nestedOsrActive) {
                    valid = false;
                    break;
                }
                const auto* compiled =
                    static_cast<const CompiledScript*>(thread->compiled);
                if (!compiled || !compiled->entry ||
                    compiled->mainThread || compiled->wasm ||
                    compiled->coroResume || compiled->aotSourceRevision) {
                    valid = false;
                    break;
                }
            }
            if (valid && source->revision() == revision) {
                // A distinct code object may be used for the final
                // partial group; check every chunk BEFORE installing any.
                std::vector<std::shared_ptr<MegaDispatchCode>> matches;
                matches.reserve((started.size()+7)/8);
                for (size_t off=0; off<started.size(); off+=8) {
                    const size_t count = std::min(size_t(8), started.size() - off);
                    if (count < 2) { valid = false; break; }
                    std::shared_ptr<MegaDispatchCode> found;
                    for (const auto& cached : megaBatchCache_) {
                        if (!cached.code || !cached.code->yieldEntry ||
                            cached.source != source ||
                            cached.revision != revision ||
                            cached.topIds.size() != count ||
                            cached.code->entries != count) continue;
                        bool same = true;
                        for (const auto& id : cached.topIds)
                            if (id != topId) { same = false; break; }
                        if (same) { found = cached.code; break; }
                    }
                    if (!found) { valid = false; break; }
                    matches.push_back(std::move(found));
                }
                if (valid && source->revision() == revision) {
                    size_t offset = 0;
                    for (const auto& code : matches) {
                        for (size_t i = 0; i < code->entries; ++i) {
                            Thread* thread = started[offset + i];
                            thread->megaDispatch = code;
                            thread->megaPc = uint32_t(2*i);
                            thread->megaRemaining = 0;
                            thread->megaReturnDepth = 0;
                            thread->megaScalarBindingsReady = false;
                            thread->megaScalarBindings.fill(nullptr);
                            thread->megaBroadcastPending = false;
                            thread->megaJoinRefs.clear();
                        }
                        offset += code->entries;
                    }
                    if (const char* trace =
                            std::getenv("XYO_JIT_MEGA_BATCH_TRACE");
                        trace && trace[0] == '1')
                        std::fprintf(stderr,
                            "[mega-receivers] homogeneous-clones=%zu "
                            "batches=%zu revision=%llu cache=hit\n",
                            started.size(), matches.size(),
                            static_cast<unsigned long long>(revision));
                    return;
                }
            }
        }
    }

    std::unordered_map<Blocks*, std::vector<Thread*>> groups;
    for (Thread* thread : started) {
        if (!thread || !runtime.containsThread(thread) ||
            thread->isKilled || thread->status == STATUS_DONE ||
            !thread->target || !thread->blockContainer ||
            !thread->isCompiled || thread->interpreterStarted ||
            thread->stackClick || thread->updateMonitor ||
            thread->fiber || thread->jitCtx || thread->megaDispatch ||
            thread->osrActive || thread->nestedOsrActive)
            continue;
        const auto* compiled =
            static_cast<const CompiledScript*>(thread->compiled);
        if (!compiled || !compiled->entry || compiled->mainThread ||
            compiled->wasm || compiled->coroResume ||
            compiled->aotSourceRevision) continue;
        const Block* hat =
            thread->blockContainer->getBlock(thread->topBlock);
        if (!hat || hat->opcode != "event_whenbroadcastreceived") continue;
        mega_yield::Source proof;
        if (!mega_yield::prove(*thread->blockContainer, *hat, proof) ||
            !thread->target->lookupVariableById(proof.variableId) ||
            (proof.hasSecondChange &&
             !thread->target->lookupVariableById(
                 proof.secondVariableId)) ||
            (proof.hasConditional &&
             ((proof.hasElseBranch &&
               !thread->target->lookupVariableById(
                   proof.elseVariableId)) ||
              !thread->target->lookupVariableById(
                  proof.conditionVariableId) ||
              (proof.hasThenSecondChange &&
               !thread->target->lookupVariableById(
                   proof.thenSecondVariableId)) ||
              (proof.hasElseSecondChange &&
               !thread->target->lookupVariableById(
                   proof.elseSecondVariableId)))) ||
            !std::all_of(proof.returnSuffixes.begin(),
                         proof.returnSuffixes.end(),
                [&](const auto& suffix) {
                    return thread->target->lookupVariableById(
                        suffix.variableId) != nullptr;
                })) continue;
        groups[thread->blockContainer].push_back(thread);
    }

    for (auto& [sourceOwner, receivers] : groups) {
        (void)sourceOwner;
        for (size_t offset = 0; offset < receivers.size(); offset += 8) {
            const size_t count = std::min(size_t(8), receivers.size()-offset);
            if (count < 2 && !singleReceiver) continue;
            std::vector<Thread*> group(
                receivers.begin() + offset, receivers.begin() + offset + count);
            Blocks* source = group.front()->blockContainer;
            if (!source) continue;
            const uint64_t revision = source->revision();
            bool sameSource = true;
            std::vector<std::string> topIds;
            topIds.reserve(group.size());
            for (Thread* thread : group) {
                if (!thread || thread->blockContainer != source ||
                    !thread->target || thread->fiber || thread->jitCtx ||
                    thread->megaDispatch) sameSource = false;
                topIds.push_back(thread->topBlock);
            }
            if (!sameSource) continue;
            std::shared_ptr<MegaDispatchCode> code;
            for (const auto& cached : megaBatchCache_) {
                if (cached.source == source &&
                    cached.revision == revision &&
                    cached.topIds == topIds && cached.code &&
                    cached.code->yieldEntry) {
                    code = cached.code;
                    break;
                }
            }
            const bool cacheHit = bool(code);
            if (!code) {
                code = impl_->backend->compileMegaYieldBatch(
                    group, runtime, scriptCounter_++);
                if (code)
                    megaBatchCache_.push_back({
                        source, revision, std::move(topIds), code});
            }
            if (!code || !code->yieldEntry ||
                code->entries != group.size() ||
                source->revision() != revision) continue;

            // Check again after ORC compilation. Any source mutation or
            // synchronous recipient restart during compilation must reject
            // the complete group rather than attach stale continuations.
            bool current = true;
            for (Thread* thread : group)
                current &= thread && runtime.containsThread(thread) &&
                           thread->blockContainer == code->sourceBlocks &&
                           !thread->fiber && !thread->jitCtx &&
                           !thread->megaDispatch && !thread->isKilled &&
                           thread->status != STATUS_DONE &&
                           thread->blockContainer->revision() ==
                               code->sourceRevision;
            if (!current) continue;
            for (size_t i = 0; i < group.size(); ++i) {
                Thread* thread = group[i];
                thread->megaDispatch = code;
                thread->megaPc = uint32_t(2*i);
                thread->megaRemaining = 0;
                thread->megaReturnDepth = 0;
                thread->megaScalarBindingsReady = false;
                thread->megaScalarBindings.fill(nullptr);
                thread->megaBroadcastPending = false;
                thread->megaJoinRefs.clear();
            }
            if (const char* trace =
                    std::getenv("XYO_JIT_MEGA_BATCH_TRACE");
                trace && trace[0] == '1')
                std::fprintf(stderr,
                    "[mega-receivers] installed=%zu target=%s "
                    "revision=%llu cache=%s\n",
                    group.size(), group.front()->target->id.c_str(),
                    static_cast<unsigned long long>(revision),
                    cacheHit ? "hit" : "miss");
        }
    }
}

const CompiledScript* JitEngine::compile(Thread& thread, Runtime& runtime,
                                         Sequencer& sequencer,
                                         const Block* topHint) {
    (void)sequencer;
    if (!ok() || !thread.target) return nullptr;
    Blocks* blocks = thread.blockContainer;
    if (!blocks) return nullptr;
    const Block* top = topHint ? topHint : blocks->getBlock(thread.topBlock);
    if (!top) return nullptr;
    pollAsync();
    if (runtime.getIsEdgeActivatedHat(top->opcode) && !wasm::fullAotActive()) {
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.noteRefusal(JitRefusalReason::EdgeActivatedHat);
        failed_.insert(top);
        return nullptr;
    }

    ScriptEntry& entry = cache_[top];
    if (entry.code) {
        if (entry.code->aotSourceRevision &&
            (entry.code->aotSourceBlocks != blocks ||
             blocks->revision() != entry.code->aotSourceRevision))
            return nullptr; // stale AOT: interpreter owns the new source
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.compileCacheHits.fetch_add(
                1, std::memory_order_relaxed);
        return entry.code.get();
    }
    if (failed_.count(top)) {
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.failedCacheHits.fetch_add(
                1, std::memory_order_relaxed);
        return nullptr;
    }

    // HotSpot can execute in the interpreter while LLVM optimizes and
    // materializes the immutable IR in a worker. Never let the worker
    // touch Thread/Runtime/Blocks or publish into the live code cache.
    // Interactive playback cannot block the render thread for hundreds
    // of milliseconds on the first appearance of a new script. Default to
    // background code generation when a renderer is attached. Keep explicit
    // XYO_JIT_ASYNC=0/1 overrides and retain synchronous behavior for CLI
    // benchmark/test runs without a renderer. OSR remains separately opt-in.
    const char* asyncSetting = std::getenv("XYO_JIT_ASYNC");
    const bool asyncForced = asyncSetting && asyncSetting[0] == '1';
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    const bool wantAsync = false;
#else
    const bool wantAsync = asyncSetting
        ? asyncSetting[0] == '1' : runtime.renderer != nullptr;
#endif
    // control_forever / control_while / control_repeat_until をトップレベル
    // に含むスクリプトは 1 スレッドを長時間〜終了まで占有する。async で
    // コンパイルしても、実行中のインタプリタスレッドは公開済みコードを
    // 採用しない（昇格は spawn 境界のみ・OSR はこれらを対象外）ため、
    // コンパイル結果が永久に使われずインタプリタのままになる。spawn 前に
    // 同期コンパイルして native で開始させる方が総コストで必ず得。
    // コンパイルはスクリプト毎に 1 回だけなので起動ブロッキングは償却される。
    // 既定 ON。XYO_JIT_SYNC_LOOP=0 または明示的 XYO_JIT_ASYNC=1 で async へ
    // 戻せる（明示指定は尊重する）。
    static const bool syncLoop = [] {
        const char* e = std::getenv("XYO_JIT_SYNC_LOOP");
        return !(e && e[0] == '0');
    }();
    bool loopScript = false;
    if (syncLoop && !asyncForced) {
        const auto it = foreverScanCache_.find(top);
        if (it != foreverScanCache_.end()) {
            loopScript = it->second;
        } else {
            loopScript = scanScriptForever(*blocks, top);
            foreverScanCache_.emplace(top, loopScript);
        }
    }
    const bool asyncEnabled = !loopScript && jitMode() == JitMode::HotSpot &&
        jitLazyMode() != JitLazyMode::On && wantAsync;
    if (asyncEnabled) {
        if (compiling_.count(top)) return nullptr;
        // Backpressure: do not retain an unbounded number of LLVM modules
        // when a project starts thousands of distinct event scripts.
        // The interpreter keeps running and a later spawn may retry.
        if (compiling_.size() >= 32) {
            if (JitCompileTelemetry::enabled())
                impl_->telemetry.asyncBackpressure.fetch_add(
                    1, std::memory_order_relaxed);
            return nullptr;
        }
        const auto prepareStarted = JitCompileTelemetry::Clock::now();
        auto task = impl_->backend->prepareAsync(
            thread, runtime, top, scriptCounter_++);
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.asyncPrepare.record(bool(task), prepareStarted);
        if (task) {
            compiling_.insert(top);
            impl_->enqueue({top, asyncGeneration_, std::move(task)});
            return nullptr;
        }
    }

    const auto source = ir::ScratchCompilationUnit::capture(*blocks, top);
    if (!source.valid()) {
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.noteRefusal(JitRefusalReason::InvalidSource);
        failed_.insert(top);
        return nullptr;
    }
    const auto compileStarted = JitCompileTelemetry::Clock::now();
    auto code = impl_->backend->compile(
        thread, runtime, top, scriptCounter_++, source);
    if (JitCompileTelemetry::enabled())
        impl_->telemetry.syncCompile.record(bool(code), compileStarted);
    if (!code) {
        if (JitCompileTelemetry::enabled())
            impl_->telemetry.noteRefusal(JitRefusalReason::SyncBackendFailure);
        failed_.insert(top);
        return nullptr;
    }
    // Scheduling policy is independent from the native code generator.
    const auto it = profiles_.find(top);
    code->shortSync = !code->mayYield && !code->mainThread &&
        it != profiles_.end() && it->second.hasLoop == 1 &&
        it->second.nodeCount > 0 && it->second.nodeCount <= 8;
    entry.code = std::move(code);
    return entry.code.get();
}

/// AOT オブジェクトをロードしてスクリプトをキャッシュへ登録する。
/// 生成コードは slot（xyo_aot_slot_N）経由でホスト資源を参照するため、
/// ここで実アドレスを書き込んでからルート登録する。
bool JitEngine::loadAot(Runtime& runtime, const void* object, size_t size,
                        uint64_t projectHash, std::string* why,
                        const aot::ProgressCallback& progress) {
    auto fail = [&](const char* m) {
        if (why) *why = m;
        return false;
    };
    if (!ok()) return fail("JIT unavailable");
    if (!object || size == 0) return fail("empty object");
    if (!impl_->aotSlots.empty()) return fail("AOT already loaded");

    aot::reportProgress(progress, aot::ProgressStage::LoadObject);
    if (impl_->aotWorkerDiag) reportAotMallocState("before_object");
    if (!impl_->backend->addObjectFile(object, size))
        return fail("addObjectFile failed");
    if (impl_->aotWorkerDiag) reportAotMallocState("after_object");
    auto* metaSym = static_cast<const char*>(impl_->backend->lookupSymbol("xyo_aot_meta"));
    if (!metaSym) return fail("xyo_aot_meta missing");
    // START-014: optional zero-copy yyjson view avoids thousands of
    // short-lived JsonValue object/map allocations during AOT loading.
    // The owning document outlives all slot and script cursor references.
    const AotMetaDocument metadata(metaSym);
    const AotMetaNode meta = metadata.root();
    if (!meta.isObject()) return fail("invalid AOT metadata");
    if (impl_->aotWorkerDiag) reportAotMallocState("after_metadata_parse");

    char hb[32];
    std::snprintf(hb, sizeof(hb), "%016llx",
                  (unsigned long long)projectHash);
    if (meta.get("hash").asString() != hb)
        return fail("project hash mismatch");

    // 文字列リテラル slot は途中で GC に晒されるため、SStr::create を
    // 呼ぶ前にルート登録しておく（未充填 slot は nullptr で無害）。
    Gc::get().addRootProvider(impl_.get(), [this](Gc& g) {
        if (!impl_) return;
        for (void** a : impl_->aotSlots) g.markPtr(*a);
    });

    const auto& slotEntries = meta.get("slots").asArray();
    const int objectVersion = int(meta.get("v").asNumber());
    if (objectVersion < 1 || objectVersion > 3)
        return fail("unsupported AOT metadata version");
    const bool packedSlots = objectVersion >= 2;
    const bool lazyCached = objectVersion == 3;
    void** packedBase = nullptr;
    if (packedSlots && !slotEntries.empty()) {
        packedBase = static_cast<void**>(
            impl_->backend->lookupSymbol("xyo_aot_slots"));
        if (!packedBase) return fail("AOT packed slots array missing");
    }
    std::vector<AotLazyCachedSlot*> lazyBySlot(
        lazyCached ? slotEntries.size() : 0, nullptr);
    size_t boundSlots = 0;
    aot::reportProgress(progress, aot::ProgressStage::BindSlots,
                        0, slotEntries.size());
    for (const AotMetaNode& sv : slotEntries) {
        const int kind = int(sv.get("k").asNumber());
        void** addr = nullptr;
        if (packedSlots) {
            // Generated v2 metadata enumerates slots in ascending order;
            // fail closed for malformed indices before touching any memory.
            const double index = sv.has("i") ? sv.get("i").asNumber() : -1.0;
            if (index != double(boundSlots) || index >= double(slotEntries.size()))
                return fail("AOT packed slot index invalid");
            addr = packedBase + boundSlots;
        } else {
            const std::string g(sv.get("g").asString());
            addr = static_cast<void**>(impl_->backend->lookupSymbol(g));
            if (!addr) return fail("AOT slot symbol missing");
        }
        void* p = nullptr;
        switch (static_cast<AotSlotKind>(kind)) {
        case AotSlotKind::VarId:
        case AotSlotKind::Name:
            impl_->aotStrings.emplace_back(sv.get("s").asString());
            p = const_cast<char*>(impl_->aotStrings.back().c_str());
            break;
        case AotSlotKind::BlockCached: {
            // キーは "targetIndex\x01blockId"（block id はターゲット間で
            // 一意とは限らない）
            const std::string key(sv.get("s").asString());
            const size_t sep = key.find('\x01');
            const size_t ti =
                sep == std::string::npos
                    ? 0
                    : size_t(std::strtoul(key.substr(0, sep).c_str(),
                                          nullptr, 10));
            const std::string id =
                sep == std::string::npos ? key : key.substr(sep + 1);
            if (ti < runtime.targets.size()) {
                Blocks* b = runtime.targets[ti]->blocks;
                if (b && b->getBlock(id)) {
                    if (lazyCached) {
                        auto descriptor =
                            std::make_unique<AotLazyCachedSlot>(b, id, b->revision());
                        p = descriptor.get();
                        lazyBySlot[boundSlots] = descriptor.get();
                        impl_->aotLazyCachedSlots.push_back(
                            std::move(descriptor));
                    } else {
                        p = b->getCachedExecute(id);
                    }
                }
            }
            if (!p) return fail("block for AOT slot not found");
            break;
        }
        case AotSlotKind::StrLit: {
            const std::string raw = hexDecode(sv.get("h").asString());
            std::u16string u(raw.size() / 2, u'\0');
            if (!u.empty())
                std::memcpy(u.data(), raw.data(), u.size() * 2);
            p = SStr::create(u);
            break;
        }
        case AotSlotKind::GpuProgram: {
            // キーは "targetIndex\x01loopBlockId"。AOT 時と同じ
            // 解析を再実行して Program を作り直す（決定論的）。
            // 失敗しても nullptr のまま — 生成コードは CPU ループへ。
            const std::string key(sv.get("s").asString());
            const size_t sep = key.find('\x01');
            const size_t ti =
                sep == std::string::npos
                    ? 0
                    : size_t(std::strtoul(key.substr(0, sep).c_str(),
                                          nullptr, 10));
            const std::string id =
                sep == std::string::npos ? key : key.substr(sep + 1);
            if (ti < runtime.targets.size()) {
                Blocks* b = runtime.targets[ti]->blocks;
                const Block* loop = b ? b->getBlock(id) : nullptr;
                if (loop) {
                    std::string gwhy;
                    if (auto pl =
                            gpu::compileParallelLoop(b, loop, &gwhy)) {
                        impl_->aotGpuProgs.push_back(
                            std::make_unique<gpu::ParallelLoop>(
                                std::move(*pl)));
                        p = &impl_->aotGpuProgs.back()->program;
                    } else if (std::getenv("XYO_AOT_VERBOSE")) {
                        std::fprintf(stderr,
                                     "xyo-jit: AOT GPU loop skip (%s): %s\n",
                                     id.c_str(), gwhy.c_str());
                    }
                }
            }
            break;
        }
        case AotSlotKind::AsciiCache:
            p = const_cast<void*>(
                static_cast<const void*>(xyo_ascii_cache()));
            break;
        case AotSlotKind::MovedHook:
            p = reinterpret_cast<void*>(penrt::movedHook());
            break;
        default:
            return fail("unknown AOT slot kind");
        }
        *addr = p;
        impl_->aotSlots.push_back(addr);
        aot::reportProgress(progress, aot::ProgressStage::BindSlots,
                            ++boundSlots, slotEntries.size());
    }
    if (impl_->aotWorkerDiag) reportAotMallocState("after_slot_bind");

    const auto& scriptEntries = meta.get("scripts").asArray();
    size_t scannedScripts = 0;
    aot::reportProgress(progress, aot::ProgressStage::RegisterScripts,
                        0, scriptEntries.size());
    int nScripts = 0;
    for (const AotMetaNode& sj : scriptEntries) {
        const auto scanned = [&] {
            aot::reportProgress(progress, aot::ProgressStage::RegisterScripts,
                                ++scannedScripts, scriptEntries.size());
        };
        const std::string topId(sj.get("top").asString());
        auto* es = impl_->backend->lookupSymbol(std::string(sj.get("entry").asString()));
        if (!es) return fail("AOT script symbol missing");
        auto cs = std::make_unique<CompiledScript>();
        cs->entry = reinterpret_cast<ScriptFn>(es);
        cs->mayYield = sj.get("mayYield").asBool();
        // Older objects lack affinity metadata (and may contain plain string
        // cache loads). Keep them serial; new objects also pin compat/GPU work.
        // Older v3 metadata has no complete per-script slot manifest.
        // Preserve its serial fallback rather than guessing worker safety.
        if (lazyCached && sj.has("lazySlots") != sj.has("gpuSlots"))
            return fail("AOT lazy script manifest incomplete");
        const bool hasManifest = lazyCached && sj.has("lazySlots") &&
                                 sj.has("gpuSlots");
        if (hasManifest && (!sj.get("lazySlots").isArray() ||
                            !sj.get("gpuSlots").isBool()))
            return fail("AOT lazy script manifest wrong type");
        cs->mainThread = !sj.has("mainThread") ||
            sj.get("mainThread").asBool() ||
            (lazyCached && !hasManifest) ||
            (hasManifest ? sj.get("gpuSlots").asBool()
                         : !impl_->aotGpuProgs.empty());
        if (hasManifest) {
            for (const AotMetaNode& iv : sj.get("lazySlots").asArray()) {
                const double n = iv.asNumber();
                if (!iv.isNumber() || !std::isfinite(n) ||
                    n < 0 || n >= double(lazyBySlot.size()) ||
                    n != std::floor(n) || !lazyBySlot[size_t(n)])
                    return fail("AOT lazy script slot manifest invalid");
                cs->aotLazyWorkerSlots.push_back(lazyBySlot[size_t(n)]);
            }
        }
        for (const AotMetaNode& pj : sj.get("procs").asArray()) {
            auto* ps = impl_->backend->lookupSymbol(std::string(pj.at(1).asString()));
            if (!ps) continue;
            cs->procedures[std::string(pj.at(0).asString())] = reinterpret_cast<ScriptFn>(ps);
        }
        const size_t ti = size_t(sj.get("ti").asNumber());
        if (ti >= runtime.targets.size()) {
            scanned();
            continue;
        }
        Target* owner = runtime.targets[ti];
        const Block* top = owner->blocks ? owner->blocks->getBlock(topId)
                                         : nullptr;
        if (!top) {
            scanned();       // skipped scripts still advance the denominator
            continue;
        }
        // AOT は全スクリプトを最適化済みで事前コンパイルしたもの —
        // 通常のコンパイルキャッシュへ登録し、再コンパイルしない。
        if (lazyCached) {
            cs->aotSourceBlocks = owner->blocks;
            cs->aotSourceRevision = owner->blocks->revision();
        }
        ScriptEntry& entry = cache_[top];
        entry.code = std::move(cs);
        entry.aot = true;
        ++nScripts;
        scanned();
    }

    if (impl_->aotWorkerDiag) reportAotMallocState("after_script_registration");
    if (std::getenv("XYO_AOT_LAZY_DIAGNOSTIC")) {
        size_t cached = 0;
        for (Target* t : runtime.targets)
            if (t && t->blocks)
                cached += t->blocks->cache().executeCached.size();
        std::fprintf(stderr,
            "[aot-lazy] v=%d descriptors=%zu loaded_cached=%zu\n",
            objectVersion, impl_->aotLazyCachedSlots.size(), cached);
    }

    if (impl_->aotWorkerDiag)
        reportAotMallocState("after_load");
#if defined(__GLIBC__)
    // START-013: strictly opt-in experiment. When lazy cache binding
    // leaves free chunks in glibc arenas, return reclaimable pages before
    // script execution. This is safe only at the AOT load/scheduler boundary,
    // and is NOT enabled by diagnostics or the default AOT v2 path.
    if (lazyCached) {
        const char* trim = std::getenv("XYO_AOT_LAZY_MALLOC_TRIM");
        if (trim && trim[0] == '1') {
            const auto started = std::chrono::steady_clock::now();
            const int reclaimed = malloc_trim(0);
            const auto usec = std::chrono::duration_cast<
                std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count();
            std::fprintf(stderr,
                "[aot-lazy-trim] reclaimed=%d time_us=%lld\n",
                reclaimed, static_cast<long long>(usec));
            if (impl_->aotWorkerDiag)
                reportAotMallocState("after_trim");
        }
    }
#endif
    std::fprintf(stderr, "aot: %d scripts precompiled (%zu slots)\n",
                 nScripts, impl_->aotSlots.size());
    if (std::getenv("XYO_AOT_VERBOSE"))
        std::fprintf(stderr, "xyo-jit: AOT loaded (%zu slots)\n",
                     impl_->aotSlots.size());
    aot::reportProgress(progress, aot::ProgressStage::Loaded);
    return true;
}

bool JitEngine::prepareAotWorker(const CompiledScript& script) const {
    // Called only by the caller-thread scheduler, not from a native worker.
    // The ordinary path is unchanged when diagnostics are disabled.
    if (!impl_->aotWorkerDiag) {
        for (AotLazyCachedSlot* slot : script.aotLazyWorkerSlots)
            if (!xyo_rt_aot_cached(slot)) return false;
        return true;
    }

    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    ++impl_->prewarmCalls;
    impl_->prewarmSlotVisits += script.aotLazyWorkerSlots.size();
    // A block can recursively materialize multiple BlockCached entries.
    // Deduplicate each Blocks owner to count recursion without double counting.
    std::unordered_map<Blocks*, size_t> before;
    for (AotLazyCachedSlot* slot : script.aotLazyWorkerSlots) {
        if (!before.contains(slot->blocks))
            before.emplace(slot->blocks, slot->blocks->cache().executeCached.size());
    }
    bool ok = true;
    for (AotLazyCachedSlot* slot : script.aotLazyWorkerSlots) {
        const bool cold = !slot->resolved.load(std::memory_order_acquire);
        if (!xyo_rt_aot_cached(slot)) {
            ok = false;
            break;
        }
        impl_->prewarmFreshSlots += cold;
    }
    for (const auto& [blocks, count] : before) {
        const size_t after = blocks->cache().executeCached.size();
        if (after >= count) impl_->prewarmCachedCreated += after - count;
    }
    if (!ok) ++impl_->prewarmFailed;
    impl_->prewarmTimeNs += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now() - start).count());
    return ok;
}

void JitEngine::invalidate() {
    ++asyncGeneration_;
    compiling_.clear();
    // Prepared jobs in the previous graph generation are safe to finish
    // (they own immutable IR) but must never be published to the new graph.
    // Pending, unstarted work can be dropped without waiting for LLVM.
    if (impl_) {
        std::lock_guard lock(impl_->mutex);
        impl_->waiting.clear();
        impl_->completed.clear();
    }
    // Keep v3 CompiledScript allocation addresses alive for suspended
    // Fibers and already-started broadcast receivers. Moving unique_ptr
    // ownership does not move the CompiledScript itself. Mark the source
    // owner invalid, so every subsequent scheduling entry rejects it.
    for (auto& [_, entry] : cache_) {
        if (entry.aot && entry.code && entry.code->aotSourceRevision) {
            entry.code->aotSourceBlocks = nullptr;
            retiredAot_.push_back(std::move(entry.code));
        }
    }
    cache_.clear();
    megaBatchCache_.clear();
    numericCache_.clear();
    numericRejected_.clear();
    procedureCache_.clear();
    profiles_.clear();
    foreverScanCache_.clear();
    failed_.clear();
    accessCache_.clear();
    ++accessGen_;   // Thread 側のキャッシュを無効化する
}

const AccessSet* JitEngine::accessFor(const Thread& thread,
                                      Runtime& runtime) {
    Target* t = thread.target;
    Blocks* blocks = thread.blockContainer;
    if (!t || !blocks) return nullptr;
    const Block* top = blocks->getBlock(thread.topBlock);
    if (!top) return nullptr;
    auto& perT = accessCache_[top];
    auto it = perT.find(t);
    if (it != perT.end()) return &it->second;
    AccessSet as = analyzeScript(runtime, *t, *blocks, top);
    auto [it2, ok] = perT.emplace(t, std::move(as));
    return &it2->second;
}

} // namespace xyo
