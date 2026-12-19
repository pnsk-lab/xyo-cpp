// xyo-cpp: LLVM 非依存 x86-64 lowering（src/jit/native/lower_native）の
// ユニットテスト。小さいモジュールを手で組み、生成コードを実行して
// 結果とレジスタ保存を検証する。
#include <cstdint>
#include <cstdio>
#include <cstring>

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
            "\"variables\":{\"vx\":[\"x\",0]},\"lists\":{},"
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
    {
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
            Fixture fx2;
            uint64_t dmg = invokeAndCheckRegs(
                reinterpret_cast<Fn>(l2.entry), &fx2.ctx);
            CHECK(dmg == 0);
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

    std::printf("test_lower_native: %d checks, %d failures\n", g_checks,
                g_fail);
    return g_fail;
}
