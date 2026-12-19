// xyo-cpp: x86-64 (System V AMD64) machine code encoder for the LLVM-free
// JIT backend. Pure byte emitter: depends only on <cstdint>/<vector>.
// No exceptions, no RTTI; errors are asserts or ignored.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xyo::native {

enum class Reg : uint8_t {
    rax = 0, rcx, rdx, rbx, rsp, rbp, rsi, rdi,
    r8, r9, r10, r11, r12, r13, r14, r15
};
enum class Xmm : uint8_t {
    xmm0 = 0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7,
    xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15
};

enum class Cond : uint8_t {
    e, ne, l, le, g, ge, b, be, a, ae, z, nz, s, ns, p, np
};

class Emitter {
public:
    struct Label {
        int32_t pos = -1; // -1 = unbound; otherwise byte offset into code_
    };

    Label newLabel();
    void bind(Label label);

    // ---- integer moves ----
    void movRR(Reg dst, Reg src);
    void movImm(Reg dst, int64_t imm);          // picks imm32-signext or imm64
    void movImm64(Reg dst, int64_t imm);        // always 48/49 B8+r imm64
    void movImm32signext(Reg dst, int32_t imm); // C7 /0 id
    void movMR(Reg dst, Reg base, int32_t disp);            // load qword
    void movRM(Reg base, int32_t disp, Reg src);            // store qword
    // [base + index*8 + disp] 形式（リスト items の添字アクセス用）。
    void movMRIdx(Reg dst, Reg base, Reg index, int32_t disp);
    void movRMIdx(Reg base, Reg index, int32_t disp, Reg src);
    void movMR32(Reg dst, Reg base, int32_t disp);          // load dword (zero-extends)
    void movRM32(Reg base, int32_t disp, Reg src);          // store dword
    void movMR8(Reg dst, Reg base, int32_t disp);           // movzbl byte load
    void movZX16MR(Reg dst, Reg base, int32_t disp);        // movzx r64, word load
    void movRM8(Reg base, int32_t disp, Reg src);           // store byte
    void lea(Reg dst, Reg base, int32_t disp);
    void leaLabel(Reg dst, Label label);   // RIP-relative lea to label (fixup)

    // ---- integer arithmetic / logic (64-bit) ----
    void addRR(Reg dst, Reg src);
    void subRR(Reg dst, Reg src);
    void andRR(Reg dst, Reg src);
    void orRR(Reg dst, Reg src);
    void xorRR(Reg dst, Reg src);
    void imulRR(Reg dst, Reg src);      // dst = dst * src (low 64)
    void addImm(Reg dst, int32_t imm);
    void subImm(Reg dst, int32_t imm);
    void andImm(Reg dst, int32_t imm);
    void orImm(Reg dst, int32_t imm);
    void xorImm(Reg dst, int32_t imm);
    void cmpImm(Reg dst, int32_t imm);
    void cmpRR(Reg a, Reg b);
    void testRR(Reg a, Reg b);
    void testImm(Reg dst, int32_t imm);
    void neg(Reg r);
    void notReg(Reg r);
    void shlImm(Reg r, uint8_t imm);
    void shrImm(Reg r, uint8_t imm);
    void sarImm(Reg r, uint8_t imm);

    // ---- control flow ----
    void push(Reg r);
    void pop(Reg r);
    void call(Reg r);                       // call *r
    void callRel32(Label label);            // direct call rel32 (fixup)
    void callAbs(const void* target);       // movabs rax,target; call rax
    void ret();
    void jmp(Label label);
    void jmpReg(Reg r);                     // jmp *r (indirect tail jump)
    void jcc(Cond cc, Label label);
    void repMovsq();                        // rep movsq (rsi -> rdi, rcx qwords)
    // Stackless coroutine suspend/resume boundary: the resumed continuation
    // has caller-saved GPR/XMM clobbered while callee-saved GPRs and frame
    // slots are restored to their suspend-time values. Forget caller-saved
    // register tags and slot-memory tags so post-resume reloads are emitted
    // (callee-saved register tags stay valid).
    void clobberCoroResume();
    void setcc(Cond cc, Reg r);             // setcc r8 (low byte of r)
    void movzx8to64(Reg dst, Reg src);      // movzbq dst, src8
    void movsxd(Reg dst, Reg src);          // movslq (sign-extend 32->64)
    void movsxdMR(Reg dst, Reg base, int32_t disp); // movslq disp(base), dst
    void cmovcc(Cond cc, Reg dst, Reg src); // cmovcc r64, r64
    void cqo();                             // sign-extend rax into rdx:rax
    void idivReg(Reg r);                    // signed divide rdx:rax by r
    void divReg(Reg r);                     // unsigned divide rdx:rax by r
    void mulReg(Reg r);                     // unsigned mul rdx:rax = rax * r
    void cvtsi2sd32(Xmm dst, Reg src);      // i32 (low bits of src) -> f64
    void cvttsd2si32(Reg dst, Xmm src);     // f64 -> i32 (truncated)

    // ---- SSE2 scalar double ----
    void movsdRR(Xmm dst, Xmm src);
    void movsdLoad(Xmm dst, Reg base, int32_t disp);
    void movsdStore(Reg base, int32_t disp, Xmm src);
    void addsd(Xmm dst, Xmm src);
    void subsd(Xmm dst, Xmm src);
    void mulsd(Xmm dst, Xmm src);
    void divsd(Xmm dst, Xmm src);
    void xorpdZero(Xmm x);          // xorpd xmm,xmm (zero)
    void andpd(Xmm dst, Xmm src);   // 66 0F 54 /r
    void cmpordpd(Xmm dst, Xmm src); // cmppd imm=3 (ordered mask)
    void cmppd(Xmm dst, Xmm src, uint8_t imm); // 66 0F C2 /r ib
    void ucomisd(Xmm a, Xmm b);
    void cvtsi2sd(Xmm dst, Reg src);  // i64 -> f64
    void cvttsd2si(Reg dst, Xmm src); // f64 -> i64 (truncate)
    void movqFromXmm(Reg dst, Xmm src); // movq r64, xmm
    void movqToXmm(Xmm dst, Reg src);   // movq xmm, r64
    void sqrtsd(Xmm dst, Xmm src);
    void roundsd(Xmm dst, Xmm src, uint8_t mode); // SSE4.1

    // ---- misc ----
    void ud2();

    // Resolve all outstanding label fixups (also done lazily by bind()).
    // Must be called before executing the code if any forward branches exist.
    void resolve();

    // レジスタ write の hook（copy-forwarding キャッシュの無効化用）。
    // hook が非 null のとき、全ての GPR/XMM write の直前に呼ばれる。
    // write に hook 自身の emit を含めないこと（再帰）。
    void (*gprWriteHook)(Reg) = nullptr;
    void (*xmmWriteHook)(Xmm) = nullptr;

    const std::vector<uint8_t>& code() const { return code_; }
    void patchU32(size_t at, uint32_t v) { patch32(at, static_cast<int32_t>(v)); }
    size_t offset() const { return code_.size(); }
    void clear();

    // AOT relocation support: offset (into code_) of the imm64 field emitted
    // by the most recent movImm64/callAbs. Relocation patching writes the
    // resolved 64-bit address there. Only meaningful right after the
    // emitting call returns.
    int64_t lastImm64At() const { return hasImm64_ ? int64_t(lastImm64At_) : -1; }
    void clearImm64Mark() { hasImm64_ = false; }

private:
    std::vector<uint8_t> code_;

    struct Fixup {
        int32_t at;    // offset of the rel32 field inside code_
        int32_t label; // index into labels_
    };
    std::vector<int32_t> labelPos_; // -1 = unbound
    std::vector<Fixup> fixups_;

    void u8(uint8_t v) { code_.push_back(v); }
    void u32(uint32_t v);
    void u64(uint64_t v);
    void patch32(size_t at, int32_t v);

    // REX prefix; w = 64-bit operand, r = extension of modrm.reg,
    // x = extension of sib.index, b = extension of modrm.rm/base.
    void rex(bool w, bool r, bool x, bool b);

    // Emit modrm (+ optional SIB) + displacement for [base + disp].
    // regField is the /r register field value (low 3 bits); its extension bit
    // must already be covered by rexR in the REX prefix emitted by caller.
    void modrmMem(uint8_t regField, Reg base, int32_t disp);
    void modrmIdx(uint8_t regField, Reg base, Reg index, int32_t disp);
    void modrmRR(uint8_t regField, uint8_t rm);

    void emitRR(uint8_t opcode, Reg dst, Reg src); // 48 89 /r style: rm=dst reg=src
    void emitRRreverse(uint8_t opcode, Reg dst, Reg src); // reg=dst rm=src (0F AF etc.)
    void emitGroup1Imm(uint8_t ext, Reg dst, int32_t imm);
    void emitShift(uint8_t ext, Reg r, uint8_t imm);

    void emitSseRR(uint8_t prefix, uint8_t opcode, Xmm dst, Xmm src);
    void emitSseMemLoad(uint8_t prefix, uint8_t opcode, Xmm dst, Reg base, int32_t disp);

    void emitRel32(int32_t labelIndex);  // emits placeholder + fixup entry
    static uint8_t condBits(Cond cc);

    // ---- シンボリック追跡（冗長 mov 除去。x86_emit.cpp 冒頭参照） ----
    size_t lastImm64At_ = 0;
    bool hasImm64_ = false;
    int symReg_[16] = {};
    int symXmm_[16] = {};
    int symMem_[32768] = {};
    std::vector<int64_t> immIds_;
    // フレッシュタグ（値同一性の番号付け）。slot タグ (1..32759) も
    // imm タグ（kSymImmBase 以下の負値）も使わない正の区間を採番する。
    // 意味: タグ T を持つレジスタは「値 T」を保持する。mem[S]=T は
    // 「スロット S の現在値は値 T」。スロットへの書き込みは全て
    // symMem_ を更新するためリンクは壊れない（helper のフレーム書き
    // 込みはあり得ない。call では mem を全域破棄済み）。
    int nextFreshTag_ = 40000;
    int freshTag() {
        int t = nextFreshTag_++;
        if (nextFreshTag_ >= (1 << 29)) nextFreshTag_ = 40000;
        return t;
    }
    int immTag(int64_t imm);
    int slotTagOf(Reg base, int32_t disp) const;
    void resetSym();
    void resetSymMem();
    void symClobberReg(Reg r);
    void symClobberXmm(Xmm x);
    void symClobberCall();
};

} // namespace xyo::native
