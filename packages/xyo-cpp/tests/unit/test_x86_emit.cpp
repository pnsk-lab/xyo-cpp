// xyo-cpp: x86-64 encoder (src/jit/native/x86_emit) ユニットテスト。
// エンコード結果を既知の正しい hex と比較し、最後に mmap した実行可能
// メモリ上で小さい関数を実際に実行して結果を検証する (x86-64 のみ)。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "jit/native/x86_emit.hpp"
#include "jit/native/exec_mem.hpp"

using namespace xyo::native;

namespace {

int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

bool bytesEq(const std::vector<uint8_t>& got,
             std::initializer_list<uint8_t> want) {
    if (got.size() != want.size())
        return false;
    size_t i = 0;
    for (uint8_t b : want) {
        if (got[i] != b)
            return false;
        ++i;
    }
    return true;
}

void expect(const char* name, Emitter& e, std::initializer_list<uint8_t> want) {
    ++g_checks;
    if (!bytesEq(e.code(), want)) {
        ++g_fail;
        std::printf("FAIL %s: got", name);
        for (uint8_t b : e.code())
            std::printf(" %02x", b);
        std::printf(" want");
        for (uint8_t b : want)
            std::printf(" %02x", b);
        std::printf("\n");
    }
    e.clear();
}

} // namespace

int test_x86_emit_main() {
    // ---- integer moves ----
    {
        Emitter e;
        e.movRR(Reg::rax, Reg::rbx);
        expect("mov rax,rbx", e, {0x48, 0x89, 0xd8});
    }
    {
        Emitter e;
        e.movRR(Reg::r8, Reg::r9);
        expect("mov r8,r9", e, {0x4d, 0x89, 0xc8});
    }
    {
        Emitter e;
        e.movRR(Reg::rdi, Reg::r12);
        expect("mov rdi,r12", e, {0x4c, 0x89, 0xe7});
    }
    {
        Emitter e;
        e.movImm64(Reg::rax, 0x1122334455667788);
        expect("movabs rax", e,
               {0x48, 0xb8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11});
    }
    {
        Emitter e;
        e.movImm64(Reg::r11, 1);
        expect("movabs r11,1", e,
               {0x49, 0xbb, 1, 0, 0, 0, 0, 0, 0, 0});
    }
    {
        Emitter e;
        e.movImm32signext(Reg::rax, 42);
        expect("mov rax,42 (c7)", e, {0x48, 0xc7, 0xc0, 42, 0, 0, 0});
    }
    {
        // movImm picks the compact sign-extended form when possible
        Emitter e;
        e.movImm(Reg::rax, 42);
        expect("movImm rax,42 compact", e, {0x48, 0xc7, 0xc0, 42, 0, 0, 0});
    }
    {
        // ...and the imm64 form when it does not fit in int32
        Emitter e;
        e.movImm(Reg::rdx, 0x1234567890LL);
        expect("movImm rdx big", e,
               {0x48, 0xba, 0x90, 0x78, 0x56, 0x34, 0x12, 0, 0, 0});
    }
    // ---- memory addressing details ----
    {
        Emitter e;
        e.movMR(Reg::rax, Reg::rsp, 8);
        expect("mov rax,[rsp+8]", e, {0x48, 0x8b, 0x44, 0x24, 0x08});
    }
    {
        Emitter e;
        e.movRM(Reg::rbp, 0, Reg::rax); // rbp disp0 must encode as disp8=0
        expect("mov [rbp],rax", e, {0x48, 0x89, 0x45, 0x00});
    }
    {
        Emitter e;
        e.movMR(Reg::rdx, Reg::r12, 0); // r12 needs SIB even at disp0
        expect("mov rdx,[r12]", e, {0x49, 0x8b, 0x14, 0x24});
    }
    {
        Emitter e;
        e.movMR(Reg::rax, Reg::rbp, 0);
        expect("mov rax,[rbp]", e, {0x48, 0x8b, 0x45, 0x00});
    }
    {
        Emitter e;
        e.movMR(Reg::r9, Reg::r13, 0x80); // disp 128 -> disp32
        expect("mov r9,[r13+0x80]", e, {0x4d, 0x8b, 0x8d, 0x80, 0, 0, 0});
    }
    {
        Emitter e;
        e.movMR(Reg::rax, Reg::rbx, 127); // 127 still fits disp8
        expect("mov rax,[rbx+127]", e, {0x48, 0x8b, 0x43, 0x7f});
    }
    {
        Emitter e;
        e.movMR(Reg::rax, Reg::rbx, -128);
        expect("mov rax,[rbx-128]", e, {0x48, 0x8b, 0x43, 0x80});
    }
    {
        Emitter e;
        e.movRM32(Reg::rsp, 4, Reg::rcx);
        expect("mov [rsp+4],ecx", e, {0x89, 0x4c, 0x24, 0x04});
    }
    {
        Emitter e;
        e.lea(Reg::rax, Reg::rbp, -8);
        expect("lea rax,[rbp-8]", e, {0x48, 0x8d, 0x45, 0xf8});
    }
    // ---- arithmetic ----
    {
        Emitter e;
        e.addRR(Reg::rax, Reg::rbx);
        expect("add rax,rbx", e, {0x48, 0x01, 0xd8});
    }
    {
        Emitter e;
        e.subRR(Reg::rax, Reg::rbx);
        expect("sub rax,rbx", e, {0x48, 0x29, 0xd8});
    }
    {
        Emitter e;
        e.cmpRR(Reg::rax, Reg::rbx);
        expect("cmp rax,rbx", e, {0x48, 0x39, 0xd8});
    }
    {
        Emitter e;
        e.addImm(Reg::rax, 1);
        expect("add rax,1", e, {0x48, 0x83, 0xc0, 0x01});
    }
    {
        Emitter e;
        e.subImm(Reg::rax, 300); // doesn't fit imm8 -> 81 id
        expect("sub rax,300", e, {0x48, 0x81, 0xe8, 0x2c, 0x01, 0, 0});
    }
    {
        Emitter e;
        e.cmpImm(Reg::rax, 10);
        expect("cmp rax,10", e, {0x48, 0x83, 0xf8, 0x0a});
    }
    {
        Emitter e;
        e.imulRR(Reg::rdi, Reg::rsi);
        expect("imul rdi,rsi", e, {0x48, 0x0f, 0xaf, 0xfe});
    }
    {
        Emitter e;
        e.testRR(Reg::rax, Reg::rax);
        expect("test rax,rax", e, {0x48, 0x85, 0xc0});
    }
    {
        Emitter e;
        e.neg(Reg::rax);
        expect("neg rax", e, {0x48, 0xf7, 0xd8});
    }
    {
        Emitter e;
        e.shlImm(Reg::rax, 3);
        expect("shl rax,3", e, {0x48, 0xc1, 0xe0, 0x03});
    }
    {
        Emitter e;
        e.sarImm(Reg::r15, 63);
        expect("sar r15,63", e, {0x49, 0xc1, 0xff, 63});
    }
    // ---- stack / control flow ----
    {
        Emitter e;
        e.push(Reg::rbp);
        expect("push rbp", e, {0x55});
    }
    {
        Emitter e;
        e.pop(Reg::rbp);
        expect("pop rbp", e, {0x5d});
    }
    {
        Emitter e;
        e.push(Reg::r12);
        expect("push r12", e, {0x41, 0x54});
    }
    {
        Emitter e;
        e.ret();
        expect("ret", e, {0xc3});
    }
    {
        Emitter e;
        e.call(Reg::rax);
        expect("call rax", e, {0xff, 0xd0});
    }
    {
        Emitter e;
        e.ud2();
        expect("ud2", e, {0x0f, 0x0b});
    }
    {
        Emitter e;
        e.setcc(Cond::e, Reg::rax);
        expect("sete al", e, {0x0f, 0x94, 0xc0});
    }
    {
        Emitter e;
        e.setcc(Cond::ne, Reg::rdi);
        expect("setne dil", e, {0x40, 0x0f, 0x95, 0xc7});
    }
    {
        Emitter e;
        e.movzx8to64(Reg::rax, Reg::rax);
        expect("movzbq rax,al", e, {0x48, 0x0f, 0xb6, 0xc0});
    }
    {
        Emitter e;
        e.movzx8to64(Reg::rbx, Reg::rbx);
        expect("movzbq rbx,bl", e, {0x48, 0x0f, 0xb6, 0xdb});
    }
    // ---- branches with forward fixups ----
    {
        Emitter e;
        auto skip = e.newLabel();
        e.movImm32signext(Reg::rax, 1);
        e.jmp(skip);
        e.movImm32signext(Reg::rax, 2);
        e.bind(skip);
        e.ret();
        e.resolve();
        expect("jmp forward fixup", e,
               {0x48, 0xc7, 0xc0, 1, 0, 0, 0, // 7 bytes
                0xe9, 7, 0, 0, 0,            // jmp +7
                0x48, 0xc7, 0xc0, 2, 0, 0, 0,
                0xc3});
    }
    {
        Emitter e;
        auto done = e.newLabel();
        e.cmpImm(Reg::rax, 0);
        e.jcc(Cond::ne, done);
        e.movImm32signext(Reg::rax, 9);
        e.bind(done);
        e.ret();
        e.resolve();
        expect("jcc forward fixup", e,
               {0x48, 0x83, 0xf8, 0,       // cmp rax,0 (4)
                0x0f, 0x85, 7, 0, 0, 0,    // jne +7
                0x48, 0xc7, 0xc0, 9, 0, 0, 0,
                0xc3});
    }
    {
        // backward jump: bind first, then jmp
        Emitter e;
        auto top = e.newLabel();
        e.bind(top);
        e.subImm(Reg::rax, 1);
        e.jmp(top);
        e.resolve();
        expect("jmp backward fixup", e,
               {0x48, 0x83, 0xe8, 1,
                0xe9, static_cast<uint8_t>(-9), 0xff, 0xff, 0xff});
    }
    {
        Emitter e;
        auto fn = e.newLabel();
        e.callRel32(fn);
        e.ret();
        e.bind(fn);
        e.ret();
        e.resolve();
        expect("call rel32 forward", e,
               {0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
    }
    // ---- SSE2 ----
    {
        Emitter e;
        e.movsdRR(Xmm::xmm0, Xmm::xmm1);
        expect("movsd xmm0,xmm1", e, {0xf2, 0x0f, 0x10, 0xc1});
    }
    {
        Emitter e;
        e.addsd(Xmm::xmm0, Xmm::xmm1);
        expect("addsd xmm0,xmm1", e, {0xf2, 0x0f, 0x58, 0xc1});
    }
    {
        Emitter e;
        e.mulsd(Xmm::xmm2, Xmm::xmm3);
        expect("mulsd xmm2,xmm3", e, {0xf2, 0x0f, 0x59, 0xd3});
    }
    {
        Emitter e;
        e.subsd(Xmm::xmm0, Xmm::xmm1);
        expect("subsd xmm0,xmm1", e, {0xf2, 0x0f, 0x5c, 0xc1});
    }
    {
        Emitter e;
        e.divsd(Xmm::xmm0, Xmm::xmm1);
        expect("divsd xmm0,xmm1", e, {0xf2, 0x0f, 0x5e, 0xc1});
    }
    {
        Emitter e;
        e.xorpdZero(Xmm::xmm0);
        expect("xorpd xmm0,xmm0", e, {0x66, 0x0f, 0x57, 0xc0});
    }
    {
        Emitter e;
        e.ucomisd(Xmm::xmm0, Xmm::xmm1);
        expect("ucomisd xmm0,xmm1", e, {0x66, 0x0f, 0x2e, 0xc1});
    }
    {
        Emitter e;
        e.cvtsi2sd(Xmm::xmm0, Reg::rax);
        expect("cvtsi2sd xmm0,rax", e, {0xf2, 0x48, 0x0f, 0x2a, 0xc0});
    }
    {
        Emitter e;
        e.cvttsd2si(Reg::rax, Xmm::xmm0);
        expect("cvttsd2si rax,xmm0", e, {0xf2, 0x48, 0x0f, 0x2c, 0xc0});
    }
    {
        Emitter e;
        e.movqToXmm(Xmm::xmm0, Reg::rax);
        expect("movq xmm0,rax", e, {0x66, 0x48, 0x0f, 0x6e, 0xc0});
    }
    {
        Emitter e;
        e.movqFromXmm(Reg::rax, Xmm::xmm0);
        expect("movq rax,xmm0", e, {0x66, 0x48, 0x0f, 0x7e, 0xc0});
    }
    {
        Emitter e;
        e.addsd(Xmm::xmm8, Xmm::xmm9);
        expect("addsd xmm8,xmm9", e, {0xf2, 0x45, 0x0f, 0x58, 0xc1});
    }
    {
        Emitter e;
        e.movsdLoad(Xmm::xmm1, Reg::rbp, 16);
        expect("movsd xmm1,[rbp+16]", e, {0xf2, 0x0f, 0x10, 0x4d, 0x10});
    }
    {
        Emitter e;
        e.movsdStore(Reg::rsp, 8, Xmm::xmm0);
        expect("movsd [rsp+8],xmm0", e, {0xf2, 0x0f, 0x11, 0x44, 0x24, 0x08});
    }
    {
        Emitter e;
        e.sqrtsd(Xmm::xmm0, Xmm::xmm1);
        expect("sqrtsd xmm0,xmm1", e, {0xf2, 0x0f, 0x51, 0xc1});
    }

    // ---- execution tests (x86-64 host only) ----
#if defined(__x86_64__) || defined(_M_X64)
    {
        // mov rax, 42; ret  -> returns 42
        Emitter e;
        ExecMem mem;
        e.movImm(Reg::rax, 42);
        e.ret();
        uint8_t* buf = mem.alloc(e.code().size());
        CHECK(buf != nullptr);
        std::memcpy(buf, e.code().data(), e.code().size());
        using Fn = int64_t (*)();
        int64_t r = reinterpret_cast<Fn>(buf)();
        CHECK(r == 42);
    }
    {
        // imul rdi, rsi; mov rax, rdi; ret -> rdi * rsi
        Emitter e;
        ExecMem mem;
        e.imulRR(Reg::rdi, Reg::rsi);
        e.movRR(Reg::rax, Reg::rdi);
        e.ret();
        uint8_t* buf = mem.alloc(e.code().size());
        CHECK(buf != nullptr);
        std::memcpy(buf, e.code().data(), e.code().size());
        mem.finalize(); // W^X hardening must not break execution
        using Fn = int64_t (*)(int64_t, int64_t);
        int64_t r = reinterpret_cast<Fn>(buf)(6, 7);
        CHECK(r == 42);
        CHECK(reinterpret_cast<Fn>(buf)(-3, 5) == -15);
    }
    {
        // loop with backward jump: sum 1..n in rax; n in rdi
        //   xor rax,rax; mov rcx,rdi; top: add rax,rcx; sub rcx,1; jne top
        // simplified: use cmp rcx,0 / jne via flags of sub
        Emitter e;
        ExecMem mem;
        e.xorRR(Reg::rax, Reg::rax);
        e.movRR(Reg::rcx, Reg::rdi);
        auto top = e.newLabel();
        e.bind(top);
        e.addRR(Reg::rax, Reg::rcx);
        e.subImm(Reg::rcx, 1);
        e.jcc(Cond::ne, top);
        e.ret();
        e.resolve();
        uint8_t* buf = mem.alloc(e.code().size());
        CHECK(buf != nullptr);
        std::memcpy(buf, e.code().data(), e.code().size());
        using Fn = int64_t (*)(int64_t);
        CHECK(reinterpret_cast<Fn>(buf)(100) == 5050);
        CHECK(reinterpret_cast<Fn>(buf)(1) == 1);
    }
    {
        // double arithmetic: (a + b) * 2 via xmm regs, SysV xmm0/xmm1 args
        //   addsd xmm0, xmm1; addsd xmm0, xmm0; ret  -> returns 2*(a+b)
        Emitter e;
        ExecMem mem;
        e.addsd(Xmm::xmm0, Xmm::xmm1);
        e.addsd(Xmm::xmm0, Xmm::xmm0);
        e.ret();
        uint8_t* buf = mem.alloc(e.code().size());
        std::memcpy(buf, e.code().data(), e.code().size());
        using Fn = double (*)(double, double);
        CHECK(reinterpret_cast<Fn>(buf)(1.5, 2.25) == 7.5);
    }
    {
        // memory round-trip: store rdi at [rsp-8] is unsafe pre-red-zone;
        // use an explicit buffer in rsi instead:
        //   mov [rsi], rdi; mov rax, [rsi]; ret
        Emitter e;
        ExecMem mem;
        e.movRM(Reg::rsi, 0, Reg::rdi);
        e.movMR(Reg::rax, Reg::rsi, 0);
        e.ret();
        uint8_t* buf = mem.alloc(e.code().size());
        std::memcpy(buf, e.code().data(), e.code().size());
        int64_t slot = 0;
        using Fn = int64_t (*)(int64_t, int64_t*);
        CHECK(reinterpret_cast<Fn>(buf)(123456789, &slot) == 123456789);
        CHECK(slot == 123456789);
    }
    {
        // ExecMem: multiple allocations land in distinct, non-null memory
        ExecMem mem;
        uint8_t* a = mem.alloc(100);
        uint8_t* b = mem.alloc(100);
        uint8_t* c = mem.alloc(1 << 18); // forces a second region
        CHECK(a && b && c);
        CHECK(a != b);
        CHECK(mem.base() != nullptr);
        CHECK(mem.allocatedBytes() >= 100 + 100 + (1 << 18));
        // move semantics
        ExecMem mem2(std::move(mem));
        CHECK(mem2.base() != nullptr);
    }
#endif

    std::printf("x86_emit: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail;
}
