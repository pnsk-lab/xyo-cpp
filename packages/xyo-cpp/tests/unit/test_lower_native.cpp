// xyo-cpp: LLVM 非依存 x86-64 lowering（src/jit/native/lower_native）の
// ユニットテスト。小さいモジュールを手で組み、生成コードを実行して
// 結果とレジスタ保存を検証する。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "jit/native/lower_native.hpp"
#include "jit/native/exec_mem.hpp"
#include "jit/jit.hpp"
#include "mlir/ir.hpp"
#include "core/value.hpp"
#include "model/target.hpp"
#include "engine/thread.hpp"
#include "engine/runtime.hpp"
#include "load/sb3.hpp"
#include "core/cast.hpp"

namespace {

int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

using namespace xyo;
using xyo::native::ExecMem;
using xyo::native::NativeLowered;
using xyo::native::lowerNative;

// callee-saved レジスタが生成コードによって保存されているか検査する
// ラッパ。rbx/rbp/r12-r15 に判別可能な値を入れて entry を呼び、戻り値
// として破壊の有無を返す。
extern "C" uint64_t invokeAndCheckRegs(void (*entry)(JitCtx*), JitCtx* ctx);
#if defined(__x86_64__) || defined(_M_X64)
asm(R"(
.globl invokeAndCheckRegs
invokeAndCheckRegs:
    push %rbp
    mov %rsp, %rbp
    push %rbx
    push %r12
    push %r13
    push %r14
    push %r15
    mov $0x1122334455667701, %rbx
    mov $0x1122334455667702, %r12
    mov $0x1122334455667703, %r13
    mov $0x1122334455667704, %r14
    mov $0x1122334455667705, %r15
    // rdi=entry rsi=ctx — SysV では entry(rdi=ctx) なので入れ替え
    mov %rsi, %rax
    mov %rdi, %rcx
    mov %rax, %rdi
    sub $8, %rsp
    call *%rcx
    add $8, %rsp
    xor %rax, %rax
    mov $0x1122334455667701, %rcx
    cmp %rcx, %rbx
    je 1f
    mov $1, %rax
1:  mov $0x1122334455667702, %rcx
    cmp %rcx, %r12
    je 2f
    or $2, %rax
2:  mov $0x1122334455667703, %rcx
    cmp %rcx, %r13
    je 3f
    or $4, %rax
3:  mov $0x1122334455667704, %rcx
    cmp %rcx, %r14
    je 4f
    or $8, %rax
4:  mov $0x1122334455667705, %rcx
    cmp %rcx, %r15
    je 5f
    or $16, %rax
5:  pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbx
    pop %rbp
    ret
)");
#else
extern "C" uint64_t invokeAndCheckRegs(void (*)(JitCtx*), JitCtx*) {
    return 0;
}
#endif

struct Fixture {
    Runtime runtime;
    Target* target = nullptr;
    std::unique_ptr<Thread> threadOwner;
    Thread* thread = nullptr;
    JitCtx ctx;
    Fixture() {
        const auto loaded = loadSb3(runtime,
            "{\"targets\":[{\"isStage\":true,\"name\":\"Stage\","
            "\"variables\":{\"vx\":[\"x\",0],\"vy\":[\"y\",0]},\"lists\":{},"
            "\"broadcasts\":{},\"blocks\":{},\"comments\":{},"
            "\"currentCostume\":0,\"costumes\":[],\"sounds\":[],"
            "\"volume\":100,\"layerOrder\":0,\"tempo\":60,"
            "\"videoTransparency\":50,\"videoState\":\"on\","
            "\"textToSpeechLanguage\":null}],\"monitors\":[],"
            "\"extensions\":[],\"meta\":{}}", nullptr);
        if (loaded.ok)
            target = runtime.getTargetForStage();
        threadOwner = std::make_unique<Thread>("probe");
        thread = threadOwner.get();
        thread->target = target;
        thread->isCompiled = true;
        std::memset(&ctx, 0, sizeof(ctx));
        ctx.thread = thread;
        ctx.target = target;
        ctx.runtime = &runtime;
        thread->jitVarSlots.resize(4, nullptr);
        ctx.varSlotData = thread->jitVarSlots.data();
    }
};

// 実行が stackless coroutine なら、scheduler と同じく完了まで resume して
// ハンドルを破棄する（テストは scheduler を通さず entry を直接呼ぶため）。
void driveCoro(const NativeLowered& l, JitCtx& ctx) {
    if (!l.coro) return;
    CHECK(l.coroResume != nullptr && l.coroDone != nullptr &&
          l.coroDestroy != nullptr);
    using ResumeFn = void (*)(void*);
    using DoneFn = bool (*)(void*);
    using DestroyFn = void (*)(void*);
    auto resume = reinterpret_cast<ResumeFn>(l.coroResume);
    auto done = reinterpret_cast<DoneFn>(l.coroDone);
    auto destroy = reinterpret_cast<DestroyFn>(l.coroDestroy);
    void* h = ctx.coroHandle;
    CHECK(h != nullptr);
    if (!h) return;
    int guard = 0;
    while (!done(h) && guard++ < 64) resume(h);
    CHECK(done(h));
    destroy(h);
    CHECK(ctx.coroHandle == nullptr);
    CHECK(ctx.coroFrame == nullptr);
}

// 環境変数を退避して一時的に設定する（テスト後に戻す）。
struct ScopedEnv {
    std::string name, old;
    bool had = false;
    ScopedEnv(const char* n, const char* v) : name(n) {
        if (const char* e = std::getenv(n)) { had = true; old = e; }
        setenv(n, v, 1);
    }
    ~ScopedEnv() {
        if (had) setenv(name.c_str(), old.c_str(), 1);
        else unsetenv(name.c_str());
    }
};

} // namespace

int test_lower_native_main() {
#if !defined(__x86_64__) && !defined(_M_X64)
    std::printf("test_lower_native: skipped (x86-64 only)\n");
    return 0;
#endif
    // モジュール: setvar(x, 1.5); setvar(x, add(getvar x, 2.5)) ; return
    mlir::Module m;
    auto* fn = m.createFunction("test_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    b.setVar("vx", "x", b.cstNum(1.5));
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Value sum = b.add(cur, b.cstNum(2.5));
    b.setVar("vx", "x", sum);
    b.createTerminator("func.return", {});

    CHECK(mlir::verify(m));

    ExecMem mem;
    NativeLowered lowered = lowerNative(m, "test_fn", mem);
    if (!lowered.ok) {
        std::printf("FAIL lowerNative: %s\n", lowered.error.c_str());
        ++g_checks; ++g_fail;
        return g_fail;
    }
    mem.finalize();
    CHECK(lowered.entry != nullptr);
    {
        FILE* fp = std::fopen("/tmp/native_test_fn.bin", "wb");
        if (fp) { std::fwrite(lowered.entry, 1, 0x200, fp); std::fclose(fp); }
    }
    CHECK(!lowered.mayYield);

    Fixture fx;
    using Fn = void (*)(JitCtx*);
    uint64_t regDamage = invokeAndCheckRegs(
        reinterpret_cast<Fn>(lowered.entry), &fx.ctx);
    CHECK(regDamage == 0);
    if (regDamage)
        std::printf("  reg damage mask: %llx\n",
                    (unsigned long long)regDamage);

    // 変数 x = 1.5 + 2.5 = 4.0 のはず。
    Variable* var = fx.thread->jitVarSlots[0];
    CHECK(var != nullptr);
    if (var) {
        CHECK(var->value.isNumber());
        if (var->value.isNumber())
            CHECK(cast::toNumber(var->value) == 4.0);
    }

    // ---- repeat ループ: x=0; repeat(5){ change x by 3 } → 15 ----
    // 明示的に stackless coroutine 経路を強制し、entry への初回呼出し後は
    // scheduler と同じく resume で完了まで駆動する。
    {
        ScopedEnv coroEnv("XYO_NATIVE_CORO", "1");
        mlir::Module m2;
        auto* fn2 = m2.createFunction("loop_fn", {mlir::Type::ctx()});
        mlir::Builder b2(m2);
        b2.setBlock(fn2->body);
        b2.setVar("vx", "x", b2.cstNum(0));
        mlir::Value count = b2.cstNum(5);
        mlir::Op* loop = b2.create("xyo.repeat", {count}, {});
        mlir::Region* region = loop->addRegion();
        mlir::Block* body = region->addBlock();
        {
            mlir::Builder nb(m2);
            nb.setBlock(body);
            nb.setVar("vx", "x", nb.add(nb.getVar("vx", "x"), nb.cstNum(3)));
            nb.createTerminator("xyo.loop_yield", {});
            nb.createTerminator("xyo.yield", {});
        }
        b2.createTerminator("func.return", {});
        CHECK(mlir::verify(m2));
        mlir::PassStats stats;
        mlir::runStandardPipeline(m2, &stats);
        CHECK(mlir::verify(m2));

        ExecMem mem2;
        NativeLowered l2 = lowerNative(m2, "loop_fn", mem2);
        if (!l2.ok) {
            std::printf("FAIL lowerNative repeat: %s\n", l2.error.c_str());
            ++g_checks; ++g_fail;
        } else {
            mem2.finalize();
            CHECK(l2.coro);
            Fixture fx2;
            uint64_t dmg = invokeAndCheckRegs(
                reinterpret_cast<Fn>(l2.entry), &fx2.ctx);
            CHECK(dmg == 0);
            driveCoro(l2, fx2.ctx);
            Variable* var2 = fx2.thread->jitVarSlots[0];
            CHECK(var2 != nullptr);
            if (var2 && var2->value.isNumber()) {
                if (cast::toNumber(var2->value) != 15.0) {
                    ++g_checks; ++g_fail;
                    std::printf("FAIL repeat result: got %g want 15\n",
                                cast::toNumber(var2->value));
                } else {
                    ++g_checks;
                }
            }
        }
    }

    // ---- Phase 2: yielding procedure call (entry -> spin_fn) with a
    // non-yielding helper procedure mixed in. spin_fn suspends in its loop;
    // the entry lazily manages spin_fn's child frame through the call-site
    // protocol (push/resume/release in JitCtx::coroFrames).
    {
        ScopedEnv coroEnv("XYO_NATIVE_CORO", "1");
        mlir::Module m3;
        // pure_fn(ctx): change x by 1; return
        auto* pure = m3.createFunction("pure_fn", {mlir::Type::ctx()});
        mlir::Builder bp(m3);
        bp.setBlock(pure->body);
        bp.setVar("vx", "x", bp.add(bp.getVar("vx", "x"), bp.cstNum(1)));
        bp.createTerminator("func.return", {});
        // spin_fn(ctx): repeat 5 { change x by 3; loop_yield; yield }; return
        auto* spin = m3.createFunction("spin_fn", {mlir::Type::ctx()});
        mlir::Builder bs(m3);
        bs.setBlock(spin->body);
        mlir::Op* loop = bs.create("xyo.repeat", {bs.cstNum(5)}, {});
        mlir::Region* region = loop->addRegion();
        mlir::Block* body = region->addBlock();
        {
            mlir::Builder nb(m3);
            nb.setBlock(body);
            nb.setVar("vx", "x", nb.add(nb.getVar("vx", "x"), nb.cstNum(3)));
            nb.createTerminator("xyo.loop_yield", {});
            nb.createTerminator("xyo.yield", {});
        }
        bs.createTerminator("func.return", {});
        // entry_fn(ctx): x=0; call pure_fn; call spin_fn; call spin_fn; return
        auto* entry = m3.createFunction("entry_fn", {mlir::Type::ctx()});
        mlir::Builder be(m3);
        be.setBlock(entry->body);
        be.setVar("vx", "x", be.cstNum(0));
        be.create("xyo.call", {}, {},
                  {{"callee", mlir::Attr::str("pure_fn")}});
        be.create("xyo.call", {}, {},
                  {{"callee", mlir::Attr::str("spin_fn")}});
        be.create("xyo.call", {}, {},
                  {{"callee", mlir::Attr::str("spin_fn")}});
        be.createTerminator("func.return", {});
        CHECK(mlir::verify(m3));
        mlir::PassStats stats;
        mlir::runStandardPipeline(m3, &stats);
        CHECK(mlir::verify(m3));

        ExecMem mem3;
        NativeLowered l3 = lowerNative(m3, "entry_fn", mem3);
        if (!l3.ok) {
            std::printf("FAIL lowerNative coro calls: %s\n",
                        l3.error.c_str());
            ++g_checks; ++g_fail;
        } else {
            mem3.finalize();
            CHECK(l3.coro);
            Fixture fx3;
            uint64_t dmg = invokeAndCheckRegs(
                reinterpret_cast<Fn>(l3.entry), &fx3.ctx);
            CHECK(dmg == 0);
            // spin_fn's first suspension lazily allocates its child handle
            // and registers it in coroFrames.
            CHECK(fx3.ctx.coroHandle != nullptr);
            driveCoro(l3, fx3.ctx);
            // Both child frames must have been released at their call sites.
            CHECK(fx3.ctx.coroFrames == nullptr);
            CHECK(fx3.ctx.coroDepth == 0);
            Variable* var3 = fx3.thread->jitVarSlots[0];
            CHECK(var3 != nullptr);
            if (var3 && var3->value.isNumber()) {
                if (cast::toNumber(var3->value) != 31.0) {
                    ++g_checks; ++g_fail;
                    std::printf("FAIL coro calls result: got %g want 31\n",
                                cast::toNumber(var3->value));
                } else {
                    ++g_checks;
                }
            }
        }
    }

    // ---- regression: warp repeat carrying a hoisted xyo.arg ----
    // ループ本体が引数値を無条件代入するケース。phi スロットを prologue
    // の arg 値スロットへ併合すると入口 edge copy が引数を上書きする。
    {
        mlir::Module ma;
        auto* afn = ma.createFunction(
            "arg_warp_repeat", {mlir::Type::ctx(), mlir::Type::i64()});
        mlir::Builder ab(ma);
        ab.setBlock(afn->body);
        mlir::Value x0 = ab.getVar("vx", "x");
        mlir::Value d0 = ab.toNum(x0);
        mlir::Value cnt = ab.cstNum(4);
        mlir::Op* rep = ab.create("xyo.repeat", {cnt, x0, d0},
                                  {mlir::Type::value(), mlir::Type::f64()});
        mlir::Block* body = rep->addRegion()->addBlock();
        mlir::Value xb; xb.type = mlir::Type::value(); xb.block = body;
        xb.argIndex = 0; body->args.push_back(xb);
        mlir::Value xd; xd.type = mlir::Type::f64(); xd.block = body;
        xd.argIndex = 1; body->args.push_back(xd);
        mlir::Builder nb(ma);
        nb.setBlock(body);
        mlir::Op* arg = nb.create("xyo.arg", {}, {mlir::Type::value()},
                                  {{"index", mlir::Attr::integer(0)}});
        mlir::Op* argd = nb.create("xyo.to_num", {arg->result(0)},
                                   {mlir::Type::f64()});
        std::string vars = "vx";
        vars += '\x1f';
        vars += "x";
        mlir::Op* wy = nb.create(
            "xyo.warp_yield", {arg->result(0), argd->result(0)},
            {mlir::Type::value(), mlir::Type::f64()},
            {{"vars", mlir::Attr::str(vars)},
             {"kinds", mlir::Attr::str("b")},
             {"wmask", mlir::Attr::str("1")}});
        nb.createTerminator("xyo.yield", {wy->result(0), wy->result(1)});
        ab.setVar("vx", "x", rep->result(0));
        ab.createTerminator("func.return", {});
        CHECK(mlir::verify(ma));
        ExecMem memA;
        NativeLowered la = lowerNative(ma, "arg_warp_repeat", memA);
        CHECK(la.ok);
        if (la.ok) {
            memA.finalize();
            Fixture fxA;
            double three = 3.0;
            int64_t bits = 0;
            std::memcpy(&bits, &three, sizeof(bits));
            using ArgFn = void (*)(JitCtx*, int64_t);
            reinterpret_cast<ArgFn>(la.entry)(&fxA.ctx, bits);
            Variable* vx = nullptr;
            if (fxA.thread->jitVarSlots.size() > 0)
                vx = fxA.thread->jitVarSlots[0];
            CHECK(vx != nullptr);
            if (vx) CHECK(vx->value.isNumber() &&
                          cast::toNumber(vx->value) == 3.0);
        }
    }

    // ---- regression: read-only loop variable is never written back ----
    // ループ内で読むだけの x は運搬 phi になるが、yield 境界/脱出で
    // 古い値を実変数へ spill してはいけない（他スクリプトの更新を潰す）。
    {
        mlir::Module mp;
        auto* pfn = mp.createFunction("readonly_loop", {mlir::Type::ctx()});
        mlir::Builder pb(mp);
        pb.setBlock(pfn->body);
        mlir::Op* rep = pb.create("xyo.repeat", {pb.cstNum(4)}, {});
        mlir::Block* body = rep->addRegion()->addBlock();
        mlir::Builder nb(mp);
        nb.setBlock(body);
        mlir::Value gx = nb.getVar("vx", "x");
        nb.setVar("vy", "y", gx);
        nb.createTerminator("xyo.loop_yield", {});
        nb.createTerminator("xyo.yield", {});
        pb.createTerminator("func.return", {});
        CHECK(mlir::verify(mp));
        mlir::PassStats ps;
        mlir::runStandardPipeline(mp, &ps);
        CHECK(mlir::verify(mp));
        const std::string ir = mp.print();
        bool writesX = false;
        for (size_t pos = ir.find("\"xyo.setvar\"");
             pos != std::string::npos;
             pos = ir.find("\"xyo.setvar\"", pos + 1)) {
            const size_t eol = ir.find('\n', pos);
            const std::string line = ir.substr(pos, eol == std::string::npos
                                                       ? std::string::npos
                                                       : eol - pos);
            if (line.find("id = \"vx\"") != std::string::npos)
                writesX = true;
        }
        CHECK(!writesX);
    }

    std::printf("test_lower_native: %d checks, %d failures\n", g_checks,
                g_fail);
    return g_fail;
}
