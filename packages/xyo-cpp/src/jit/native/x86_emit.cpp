// xyo-cpp: x86-64 (System V AMD64) machine code encoder implementation.
// Pure byte emission; no external dependencies beyond <cstdint>/<vector>.

#include "jit/native/x86_emit.hpp"

#include <cassert>
#include <cstring>

namespace xyo::native {

namespace {
constexpr uint8_t idx(Reg r) { return static_cast<uint8_t>(r); }
constexpr uint8_t xidx(Xmm x) { return static_cast<uint8_t>(x); }
constexpr bool ext(uint8_t i) { return i >= 8; }
} // namespace

void Emitter::u32(uint32_t v) {
    code_.push_back(static_cast<uint8_t>(v));
    code_.push_back(static_cast<uint8_t>(v >> 8));
    code_.push_back(static_cast<uint8_t>(v >> 16));
    code_.push_back(static_cast<uint8_t>(v >> 24));
}
void Emitter::u64(uint64_t v) {
    for (int i = 0; i < 8; ++i)
        code_.push_back(static_cast<uint8_t>(v >> (i * 8)));
}
void Emitter::patch32(size_t at, int32_t v) {
    assert(at + 4 <= code_.size());
    uint32_t uv = static_cast<uint32_t>(v);
    code_[at + 0] = static_cast<uint8_t>(uv);
    code_[at + 1] = static_cast<uint8_t>(uv >> 8);
    code_[at + 2] = static_cast<uint8_t>(uv >> 16);
    code_[at + 3] = static_cast<uint8_t>(uv >> 24);
}

void Emitter::rex(bool w, bool r, bool x, bool b) {
    uint8_t v = static_cast<uint8_t>(0x40 | (w ? 8 : 0) | (r ? 4 : 0) |
                                     (x ? 2 : 0) | (b ? 1 : 0));
    if (v != 0x40)
        u8(v);
}

// modrm + optional SIB + displacement for [base + disp], 64-bit addressing.
void Emitter::modrmMem(uint8_t regField, Reg base, int32_t disp) {
    uint8_t b = static_cast<uint8_t>(idx(base) & 7);
    bool needsSib = (base == Reg::rsp || base == Reg::r12);
    // mod selection: rbp/r13 cannot use mod=00 (that means RIP-relative /
    // disp32-with-no-base), so disp==0 must be encoded as disp8=0.
    bool disp0ok = (base != Reg::rbp && base != Reg::r13);
    uint8_t mod;
    if (disp == 0 && disp0ok)
        mod = 0;
    else if (disp >= -128 && disp <= 127)
        mod = 1;
    else
        mod = 2;
    uint8_t rm = needsSib ? 4 : b;
    u8(static_cast<uint8_t>((mod << 6) | ((regField & 7) << 3) | rm));
    if (needsSib) {
        // scale=0, index=4 (none), base=base low bits
        u8(static_cast<uint8_t>((0 << 6) | (4 << 3) | b));
    }
    if (mod == 1)
        u8(static_cast<uint8_t>(disp));
    else if (mod == 2)
        u32(static_cast<uint32_t>(disp));
}

void Emitter::modrmRR(uint8_t regField, uint8_t rm) {
    u8(static_cast<uint8_t>(0xC0 | ((regField & 7) << 3) | (rm & 7)));
}

// [base + index*8 + disp]。index は rsp 不可（呼出し側は rax/rcx 等）。
void Emitter::modrmIdx(uint8_t regField, Reg base, Reg index, int32_t disp) {
    const uint8_t b = static_cast<uint8_t>(idx(base) & 7);
    const uint8_t i = static_cast<uint8_t>(idx(index) & 7);
    const bool disp0ok = (base != Reg::rbp && base != Reg::r13);
    uint8_t mod;
    if (disp == 0 && disp0ok)
        mod = 0;
    else if (disp >= -128 && disp <= 127)
        mod = 1;
    else
        mod = 2;
    u8(static_cast<uint8_t>((mod << 6) | ((regField & 7) << 3) | 4));
    u8(static_cast<uint8_t>((3 << 6) | (i << 3) | b));  // scale=8
    if (mod == 1)
        u8(static_cast<uint8_t>(disp));
    else if (mod == 2)
        u32(static_cast<uint32_t>(disp));
}

void Emitter::movMRIdx(Reg dst, Reg base, Reg index, int32_t disp) {
    rex(true, ext(idx(dst)), ext(idx(index)), ext(idx(base)));
    u8(0x8B);
    modrmIdx(idx(dst), base, index, disp);
    symClobberReg(dst);
}

void Emitter::movRMIdx(Reg base, Reg index, int32_t disp, Reg src) {
    rex(true, ext(idx(src)), ext(idx(index)), ext(idx(base)));
    u8(0x89);
    modrmIdx(idx(src), base, index, disp);
}

// ---- labels / fixups ----

Emitter::Label Emitter::newLabel() {
    labelPos_.push_back(-1);
    return Label{-1 - static_cast<int32_t>(labelPos_.size() - 1)};
}

void Emitter::bind(Label label) {
    int32_t li = -1 - label.pos;
    assert(li >= 0 && li < static_cast<int32_t>(labelPos_.size()));
    // 直前に emit した無条件 jmp がこのラベルへの jump-to-next なら
    // 削除する（while/repeat の preheader や if の merge で頻出）。
    if (code_.size() >= 5 && !fixups_.empty()) {
        const Fixup& f = fixups_.back();
        if (f.label == li &&
            f.at == static_cast<int32_t>(code_.size()) - 4 &&
            code_[code_.size() - 5] == 0xE9) {
            code_.resize(code_.size() - 5);
            fixups_.pop_back();
        }
    }
    labelPos_[li] = static_cast<int32_t>(code_.size());
    // 制御フローの合流点: シンボリック追跡を全て破棄する（どの経路の
    // 状態でも安全に落ちるようにするため）。
    resetSym();
}

void Emitter::resolve() {
    for (const Fixup& f : fixups_) {
        int32_t target = labelPos_[f.label];
        assert(target >= 0);
        // rel32 is relative to the end of the instruction, i.e. at+4.
        patch32(static_cast<size_t>(f.at), target - (f.at + 4));
    }
    fixups_.clear();
}

void Emitter::emitRel32(int32_t labelIndex) {
    fixups_.push_back(Fixup{static_cast<int32_t>(code_.size()), labelIndex});
    u32(0); // patched by resolve()
}

uint8_t Emitter::condBits(Cond cc) {
    switch (cc) {
    case Cond::e: case Cond::z:   return 0x4;
    case Cond::ne: case Cond::nz: return 0x5;
    case Cond::l:  return 0xC;
    case Cond::le: return 0xE;
    case Cond::g:  return 0xF;
    case Cond::ge: return 0xD;
    case Cond::b:  return 0x2;
    case Cond::be: return 0x6;
    case Cond::a:  return 0x7;
    case Cond::ae: return 0x3;
    case Cond::s:  return 0x8;
    case Cond::p:  return 0xA;
    case Cond::np: return 0xB;
    case Cond::ns: return 0x9;
    }
    return 0x4;
}

// ---- integer moves ----
//
// シンボリック追跡（冗長コピーの削除）:
//   レジスタ内容を「タグ」で追跡する。タグは (a) フレームスロット
//   [rbp+off]（正の int: -(disp+8) エンコード）、(b) 既知の imm64
//   （負の int: id を interner が採番）。mem = そのスロットに直近で
//   書かれたタグ。合流点（bind）・call・非 rbp アクセスで全域破棄
//   するので転送は常に安全側。rbp スロットは生成コード自身だけが
//   書く（helper はアクセスしない）ため call をまたいでも mem タグは
//   保持できるが、outptr 経由で関数がフレームを書く可能性があるため
//   call 時に mem だけは破棄する。
namespace {
constexpr int kSymImmBase = -(1 << 30);
}
int Emitter::immTag(int64_t imm) {
    for (size_t i = 0; i < immIds_.size(); ++i)
        if (immIds_[i] == imm) return kSymImmBase - static_cast<int>(i);
    if (immIds_.size() < 1024) {
        immIds_.push_back(imm);
        return kSymImmBase - static_cast<int>(immIds_.size() - 1);
    }
    return 0; // 追跡しきれない — タグなし扱い
}
int Emitter::slotTagOf(Reg base, int32_t disp) const {
    if (base != Reg::rbp) return 0;
    if (disp >= -8 || disp <= -32768) return 0;
    return -(disp + 8); // 1..32759（正）
}
void Emitter::resetSym() {
    std::memset(symReg_, 0, sizeof(symReg_));
    std::memset(symXmm_, 0, sizeof(symXmm_));
    std::memset(symMem_, 0, sizeof(symMem_));
}
void Emitter::resetSymMem() { std::memset(symMem_, 0, sizeof(symMem_)); }
void Emitter::symClobberReg(Reg r) { symReg_[idx(r) & 15] = 0; }
void Emitter::symClobberXmm(Xmm x) { symXmm_[xidx(x) & 15] = 0; }
void Emitter::symClobberCall() {
    // caller-saved は全て破壊。callee-saved（rbx/rbp/rsp/r12-r15）は
    // helper が保存するのでタグ維持。mem は outptr 経由のフレーム書き
    // 込みがあり得るため破棄。
    for (int r = 0; r < 16; ++r) {
        if (r == idx(Reg::rbx) || r == idx(Reg::rbp) || r == idx(Reg::rsp) ||
            r >= idx(Reg::r12))
            continue;
        symReg_[r] = 0;
    }
    std::memset(symXmm_, 0, sizeof(symXmm_));
    resetSymMem();
}

void Emitter::movRR(Reg dst, Reg src) {
    const int st = symReg_[idx(src) & 15];
    if (st && symReg_[idx(dst) & 15] == st) {
        return; // 既に同じ値（タグ一致）— コピー自体が不要
    }
    rex(true, ext(idx(src)), false, ext(idx(dst)));
    u8(0x89); // mov r/m64, r64
    modrmRR(idx(src), idx(dst));
    symReg_[idx(dst) & 15] = symReg_[idx(src) & 15];
}

void Emitter::movImm64(Reg dst, int64_t imm) {
    rex(true, false, false, ext(idx(dst)));
    u8(static_cast<uint8_t>(0xB8 + (idx(dst) & 7)));
    lastImm64At_ = code_.size();
    hasImm64_ = true;
    u64(static_cast<uint64_t>(imm));
    symReg_[idx(dst) & 15] = immTag(imm);
}

void Emitter::movImm32signext(Reg dst, int32_t imm) {
    rex(true, false, false, ext(idx(dst)));
    u8(0xC7); // mov r/m64, imm32 (sign-extended)
    modrmRR(0, idx(dst));
    u32(static_cast<uint32_t>(imm));
    symReg_[idx(dst) & 15] = immTag(static_cast<int64_t>(imm));
}

void Emitter::movImm(Reg dst, int64_t imm) {
    int64_t sext = static_cast<int64_t>(static_cast<int32_t>(imm));
    if (sext == imm)
        movImm32signext(dst, static_cast<int32_t>(imm));
    else
        movImm64(dst, imm);
}

void Emitter::movMR(Reg dst, Reg base, int32_t disp) {
    const int slot = slotTagOf(base, disp);
    if (slot) {
        const int m = symMem_[slot];
        if (m && symReg_[idx(dst) & 15] == m) {
            return; // 既にその値を持っている
        }
    }
    rex(true, ext(idx(dst)), false, ext(idx(base)));
    u8(0x8B); // mov r64, r/m64
    modrmMem(idx(dst), base, disp);
    symReg_[idx(dst) & 15] = slot ? symMem_[slot] : 0;
}

void Emitter::movRM(Reg base, int32_t disp, Reg src) {
    const int slot = slotTagOf(base, disp);
    const int st = symReg_[idx(src) & 15];
    if (slot) {
        if (st && symMem_[slot] == st) {
            return; // 既にその値が入っている
        }
    } else {
        // 生成コード以外（またはフレーム外）への書き込み:
        // フレームスロットとは重ならないので mem タグは維持できる。
    }
    rex(true, ext(idx(src)), false, ext(idx(base)));
    u8(0x89); // mov r/m64, r64
    modrmMem(idx(src), base, disp);
    if (slot) {
        int tag = st;
        if (!tag) {
            // 無タグの store: 値同一性のフレッシュタグで reg と mem を
            // リンクする。後続の load/コピーが省略できる。
            tag = freshTag();
            symReg_[idx(src) & 15] = tag;
        }
        symMem_[slot] = tag;
    }
}

void Emitter::movMR32(Reg dst, Reg base, int32_t disp) {
    rex(false, ext(idx(dst)), false, ext(idx(base)));
    u8(0x8B);
    modrmMem(idx(dst), base, disp);
    symClobberReg(dst);
}

void Emitter::movRM32(Reg base, int32_t disp, Reg src) {
    rex(false, ext(idx(src)), false, ext(idx(base)));
    u8(0x89);
    modrmMem(idx(src), base, disp);
    const int slot = slotTagOf(base, disp);
    if (slot) symMem_[slot] = 0;
}

void Emitter::movMR8(Reg dst, Reg base, int32_t disp) {
    rex(false, ext(idx(dst)), false, ext(idx(base)));
    u8(0x0F);
    u8(0xB6); // movzx r32, r/m8 (zero-extends to 64)
    modrmMem(idx(dst), base, disp);
    symClobberReg(dst);
}

void Emitter::movZX16MR(Reg dst, Reg base, int32_t disp) {
    rex(true, ext(idx(dst)), false, ext(idx(base)));
    u8(0x0F);
    u8(0xB7); // movzx r64, r/m16
    modrmMem(idx(dst), base, disp);
    symClobberReg(dst);
}

void Emitter::movRM8(Reg base, int32_t disp, Reg src) {
    // byte store: any REX prefix selects sil/dil/spl/bpl over ah/bh;
    // emit one explicitly when a low byte reg 4..7 is the source and no
    // extension bits are otherwise needed.
    bool extAny = ext(idx(src)) || ext(idx(base));
    bool needRex = extAny || idx(src) >= 4;
    if (needRex) {
        if (extAny)
            rex(false, ext(idx(src)), false, ext(idx(base)));
        else
            u8(0x40);
    }
    u8(0x88); // mov r/m8, r8
    modrmMem(idx(src), base, disp);
    const int slot = slotTagOf(base, disp);
    if (slot) symMem_[slot] = 0;
}

void Emitter::lea(Reg dst, Reg base, int32_t disp) {
    rex(true, ext(idx(dst)), false, ext(idx(base)));
    u8(0x8D);
    modrmMem(idx(dst), base, disp);
    symClobberReg(dst);
}

void Emitter::leaLabel(Reg dst, Label label) {
    // lea dst, [rip + disp32]。disp32 は命令末尾からの相対なので、
    // callRel32/jmp と同じ fixup（at+4 が命令末尾）を再利用できる。
    rex(true, ext(idx(dst)), false, false);
    u8(0x8D);
    u8(static_cast<uint8_t>((0 << 6) | ((idx(dst) & 7) << 3) | 5));
    fixups_.push_back(Fixup{static_cast<int32_t>(code_.size()),
                            -1 - label.pos});
    u32(0);
    symClobberReg(dst);
}

// ---- integer arithmetic ----

void Emitter::emitRR(uint8_t opcode, Reg dst, Reg src) {
    // r/m64 = dst, reg = src  (89/01/29/21/09/31/39/85 style)
    rex(true, ext(idx(src)), false, ext(idx(dst)));
    u8(opcode);
    modrmRR(idx(src), idx(dst));
    // cmp/test は書き戻さない。0x39/0x85 を除いて破壊。
    if (opcode != 0x39 && opcode != 0x85) symClobberReg(dst);
}

void Emitter::emitRRreverse(uint8_t opcode2, Reg dst, Reg src) {
    // 0F xx /r with reg = dst, r/m64 = src (imul/movzx style)
    rex(true, ext(idx(dst)), false, ext(idx(src)));
    u8(0x0F);
    u8(opcode2);
    modrmRR(idx(dst), idx(src));
}

void Emitter::addRR(Reg dst, Reg src) { emitRR(0x01, dst, src); }
void Emitter::orRR(Reg dst, Reg src)  { emitRR(0x09, dst, src); }
void Emitter::andRR(Reg dst, Reg src) { emitRR(0x21, dst, src); }
void Emitter::subRR(Reg dst, Reg src) { emitRR(0x29, dst, src); }
void Emitter::xorRR(Reg dst, Reg src) { emitRR(0x31, dst, src); }
void Emitter::cmpRR(Reg a, Reg b)     { emitRR(0x39, a, b); }
void Emitter::testRR(Reg a, Reg b)    { emitRR(0x85, a, b); }
void Emitter::testImm(Reg dst, int32_t imm) {
    // 64-bit TEST r/m64, imm32 (0x3f 等の小定数用)。フラグのみ更新。
    rex(true, false, false, idx(dst));
    u8(0xF7);
    modrmRR(0, idx(dst));
    u32(static_cast<uint32_t>(imm));
}

void Emitter::imulRR(Reg dst, Reg src) {
    emitRRreverse(0xAF, dst, src);
    symClobberReg(dst);
}

void Emitter::emitGroup1Imm(uint8_t extField, Reg dst, int32_t imm) {
    // cmpImm (extField 7) は書き戻さない。
    if (extField != 7) symClobberReg(dst);
    rex(true, false, false, ext(idx(dst)));
    if (imm >= -128 && imm <= 127) {
        u8(0x83);
        modrmRR(extField, idx(dst));
        u8(static_cast<uint8_t>(imm));
    } else {
        u8(0x81);
        modrmRR(extField, idx(dst));
        u32(static_cast<uint32_t>(imm));
    }
}
void Emitter::addImm(Reg dst, int32_t imm) { emitGroup1Imm(0, dst, imm); }
void Emitter::orImm(Reg dst, int32_t imm)  { emitGroup1Imm(1, dst, imm); }
void Emitter::andImm(Reg dst, int32_t imm) { emitGroup1Imm(4, dst, imm); }
void Emitter::subImm(Reg dst, int32_t imm) { emitGroup1Imm(5, dst, imm); }
void Emitter::xorImm(Reg dst, int32_t imm) { emitGroup1Imm(6, dst, imm); }
void Emitter::cmpImm(Reg dst, int32_t imm) { emitGroup1Imm(7, dst, imm); }

void Emitter::neg(Reg r) {
    symClobberReg(r);
    rex(true, false, false, ext(idx(r)));
    u8(0xF7);
    modrmRR(3, idx(r));
}
void Emitter::notReg(Reg r) {
    symClobberReg(r);
    rex(true, false, false, ext(idx(r)));
    u8(0xF7);
    modrmRR(2, idx(r));
}

void Emitter::emitShift(uint8_t extField, Reg r, uint8_t imm) {
    symClobberReg(r);
    rex(true, false, false, ext(idx(r)));
    if (imm == 1) {
        u8(0xD1);
        modrmRR(extField, idx(r));
    } else {
        u8(0xC1);
        modrmRR(extField, idx(r));
        u8(imm);
    }
}
void Emitter::shlImm(Reg r, uint8_t imm) { emitShift(4, r, imm); }
void Emitter::shrImm(Reg r, uint8_t imm) { emitShift(5, r, imm); }
void Emitter::sarImm(Reg r, uint8_t imm) { emitShift(7, r, imm); }

void Emitter::movsxd(Reg dst, Reg src) {
    rex(true, ext(idx(dst)), false, ext(idx(src)));
    u8(0x63);
    modrmRR(idx(dst), idx(src));
    symClobberReg(dst);
}

void Emitter::movsxdMR(Reg dst, Reg base, int32_t disp) {
    rex(true, ext(idx(dst)), false, ext(idx(base)));
    u8(0x63);
    modrmMem(idx(dst), base, disp);
    symClobberReg(dst);
}

void Emitter::movzx8to64(Reg dst, Reg src) {
    // REX.W is always present here, which also selects sil/dil/spl/bpl
    // instead of ah/ch/dh/bh for byte regs 4..7.
    rex(true, ext(idx(dst)), false, ext(idx(src)));
    u8(0x0F);
    u8(0xB6);
    modrmRR(idx(dst), idx(src));
    symClobberReg(dst);
}

// ---- control flow ----

void Emitter::push(Reg r) {
    if (ext(idx(r)))
        rex(false, false, false, true);
    u8(static_cast<uint8_t>(0x50 + (idx(r) & 7)));
}
void Emitter::pop(Reg r) {
    if (ext(idx(r)))
        rex(false, false, false, true);
    u8(static_cast<uint8_t>(0x58 + (idx(r) & 7)));
    symClobberReg(r);
}

void Emitter::call(Reg r) {
    if (ext(idx(r)))
        rex(false, false, false, true);
    u8(0xFF);
    modrmRR(2, idx(r));
    symClobberCall();
}

void Emitter::callRel32(Label label) {
    int32_t li = -1 - label.pos;
    assert(li >= 0 && li < static_cast<int32_t>(labelPos_.size()));
    u8(0xE8);
    emitRel32(li);
    symClobberCall();
}

void Emitter::callAbs(const void* target) {
    // movabs rax, imm64; call rax — always reaches anywhere in 64-bit space.
    movImm64(Reg::rax, reinterpret_cast<int64_t>(target));
    call(Reg::rax);
}

void Emitter::ret() {
    u8(0xC3);
    resetSym();
}

void Emitter::jmp(Label label) {
    int32_t li = -1 - label.pos;
    assert(li >= 0 && li < static_cast<int32_t>(labelPos_.size()));
    u8(0xE9);
    emitRel32(li);
}

void Emitter::jmpReg(Reg r) {
    // jmp r/m64: FF /4
    rex(false, false, false, ext(idx(r)));
    u8(0xFF);
    modrmRR(4, idx(r));
    resetSym();
}

void Emitter::repMovsq() {
    // rep movsq (F3 48 A5): [rdi..] <- [rsi..], rcx qwords. DF=0 per SysV ABI.
    symClobberReg(Reg::rsi);
    symClobberReg(Reg::rdi);
    symClobberReg(Reg::rcx);
    u8(0xF3);
    u8(0x48);
    u8(0xA5);
}

void Emitter::clobberCoroResume() { symClobberCall(); }

void Emitter::jcc(Cond cc, Label label) {
    int32_t li = -1 - label.pos;
    assert(li >= 0 && li < static_cast<int32_t>(labelPos_.size()));
    u8(0x0F);
    u8(static_cast<uint8_t>(0x80 + condBits(cc)));
    emitRel32(li);
}

void Emitter::setcc(Cond cc, Reg r) {
    symClobberReg(r);
    // byte access to regs 4..7 (sil/dil/spl/bpl) requires a REX prefix
    if (idx(r) >= 4 && idx(r) < 8)
        u8(0x40);
    else if (idx(r) >= 8)
        u8(0x41); // REX.B
    u8(0x0F);
    u8(static_cast<uint8_t>(0x90 + condBits(cc)));
    modrmRR(0, idx(r));
}

// ---- SSE2 scalar double ----

void Emitter::emitSseRR(uint8_t prefix, uint8_t opcode, Xmm dst, Xmm src) {
    // reg field = dst xmm, r/m = src xmm. REX has no W for these.
    if (prefix)
        u8(prefix);
    if (ext(xidx(dst)) || ext(xidx(src)))
        rex(false, ext(xidx(dst)), false, ext(xidx(src)));
    u8(0x0F);
    u8(opcode);
    modrmRR(xidx(dst), xidx(src));
}

void Emitter::emitSseMemLoad(uint8_t prefix, uint8_t opcode, Xmm dst,
                             Reg base, int32_t disp) {
    if (prefix)
        u8(prefix);
    rex(false, ext(xidx(dst)), false, ext(idx(base)));
    u8(0x0F);
    u8(opcode);
    modrmMem(xidx(dst), base, disp);
}

void Emitter::movsdRR(Xmm dst, Xmm src) {
    const int st = symXmm_[xidx(src) & 15];
    if (st && symXmm_[xidx(dst) & 15] == st) return; // 既に同じ値
    emitSseRR(0xF2, 0x10, dst, src);
    symXmm_[xidx(dst) & 15] = symXmm_[xidx(src) & 15];
}

void Emitter::movsdLoad(Xmm dst, Reg base, int32_t disp) {
    const int slot = slotTagOf(base, disp);
    if (slot) {
        const int m = symMem_[slot];
        if (m && symXmm_[xidx(dst) & 15] == m) return; // 既にその値を持つ
    }
    emitSseMemLoad(0xF2, 0x10, dst, base, disp);
    symXmm_[xidx(dst) & 15] = slot ? symMem_[slot] : 0;
}

void Emitter::movsdStore(Reg base, int32_t disp, Xmm src) {
    const int slot = slotTagOf(base, disp);
    const int st = symXmm_[xidx(src) & 15];
    if (slot && st && symMem_[slot] == st) return; // 既にその値が入っている
    u8(0xF2);
    rex(false, ext(xidx(src)), false, ext(idx(base)));
    u8(0x0F);
    u8(0x11);
    modrmMem(xidx(src), base, disp);
    if (slot) {
        int tag = st;
        if (!tag) {
            tag = freshTag();
            symXmm_[xidx(src) & 15] = tag;
        }
        symMem_[slot] = tag;
    }
}

void Emitter::addsd(Xmm dst, Xmm src) {
    emitSseRR(0xF2, 0x58, dst, src);
    symClobberXmm(dst);
}
void Emitter::subsd(Xmm dst, Xmm src) {
    emitSseRR(0xF2, 0x5C, dst, src);
    symClobberXmm(dst);
}
void Emitter::mulsd(Xmm dst, Xmm src) {
    emitSseRR(0xF2, 0x59, dst, src);
    symClobberXmm(dst);
}
void Emitter::divsd(Xmm dst, Xmm src) {
    emitSseRR(0xF2, 0x5E, dst, src);
    symClobberXmm(dst);
}
void Emitter::sqrtsd(Xmm dst, Xmm src) {
    emitSseRR(0xF2, 0x51, dst, src);
    symClobberXmm(dst);
}
void Emitter::xorpdZero(Xmm x) {
    emitSseRR(0x66, 0x57, x, x);
    symClobberXmm(x);
}
void Emitter::andpd(Xmm dst, Xmm src) {
    emitSseRR(0x66, 0x54, dst, src);
    symClobberXmm(dst);
}
void Emitter::cmppd(Xmm dst, Xmm src, uint8_t imm) {
    u8(0x66);
    if (ext(xidx(dst)) || ext(xidx(src)))
        rex(false, ext(xidx(dst)), false, ext(xidx(src)));
    u8(0x0F);
    u8(0xC2);
    modrmRR(xidx(dst), xidx(src));
    u8(imm);
    symClobberXmm(dst);
}
void Emitter::cmpordpd(Xmm dst, Xmm src) { cmppd(dst, src, 7); }
void Emitter::ucomisd(Xmm a, Xmm b) { emitSseRR(0x66, 0x2E, a, b); }

void Emitter::roundsd(Xmm dst, Xmm src, uint8_t mode) {
    u8(0x66);
    if (ext(xidx(dst)) || ext(xidx(src)))
        rex(false, ext(xidx(dst)), false, ext(xidx(src)));
    u8(0x0F);
    u8(0x3A);
    u8(0x0B);
    modrmRR(xidx(dst), xidx(src));
    u8(mode);
    symClobberXmm(dst);
}

void Emitter::cvtsi2sd(Xmm dst, Reg src) {
    u8(0xF2);
    rex(true, ext(xidx(dst)), false, ext(idx(src)));
    u8(0x0F);
    u8(0x2A);
    modrmRR(xidx(dst), idx(src));
    symClobberXmm(dst);
}

void Emitter::cvttsd2si(Reg dst, Xmm src) {
    u8(0xF2);
    rex(true, ext(idx(dst)), false, ext(xidx(src)));
    u8(0x0F);
    u8(0x2C);
    modrmRR(idx(dst), xidx(src));
    symClobberReg(dst);
}

void Emitter::movqToXmm(Xmm dst, Reg src) {
    // movq xmm, r/m64 : 66 REX.W 0F 6E /r (reg = xmm)
    u8(0x66);
    rex(true, ext(xidx(dst)), false, ext(idx(src)));
    u8(0x0F);
    u8(0x6E);
    modrmRR(xidx(dst), idx(src));
    symClobberXmm(dst);
}

void Emitter::movqFromXmm(Reg dst, Xmm src) {
    // movq r/m64, xmm : 66 REX.W 0F 7E /r (reg = xmm)
    u8(0x66);
    rex(true, ext(xidx(src)), false, ext(idx(dst)));
    u8(0x0F);
    u8(0x7E);
    modrmRR(xidx(src), idx(dst));
    symClobberReg(dst);
}

// ---- misc ----

void Emitter::ud2() {
    u8(0x0F);
    u8(0x0B);
}

void Emitter::clear() {
    code_.clear();
    fixups_.clear();
    labelPos_.clear();
}



void Emitter::cmovcc(Cond cc, Reg dst, Reg src) {
    symClobberReg(dst);
    // 0F 40+cc /r — reg = dst, r/m = src
    rex(true, ext(idx(dst)), false, ext(idx(src)));
    u8(0x0F);
    u8(static_cast<uint8_t>(0x40 + condBits(cc)));
    modrmRR(idx(dst), idx(src));
}

void Emitter::cqo() {
    u8(0x48);
    u8(0x99);
    symClobberReg(Reg::rdx);
}

void Emitter::idivReg(Reg r) {
    if (ext(idx(r)))
        rex(true, false, false, true);
    else
        rex(true, false, false, false);
    u8(0xF7);
    modrmRR(7, idx(r));
    symClobberReg(Reg::rax);
    symClobberReg(Reg::rdx);
}

void Emitter::divReg(Reg r) {
    if (ext(idx(r)))
        rex(true, false, false, true);
    else
        rex(true, false, false, false);
    u8(0xF7);
    modrmRR(6, idx(r));
    symClobberReg(Reg::rax);
    symClobberReg(Reg::rdx);
}

void Emitter::mulReg(Reg r) {
    if (ext(idx(r)))
        rex(true, false, false, true);
    else
        rex(true, false, false, false);
    u8(0xF7);
    modrmRR(4, idx(r));
    symClobberReg(Reg::rax);
    symClobberReg(Reg::rdx);
}

void Emitter::cvtsi2sd32(Xmm dst, Reg src) {
    // F2 REX(no W) 0F 2A /r — 32-bit integer source (low bits of src reg)
    u8(0xF2);
    rex(false, ext(xidx(dst)), false, ext(idx(src)));
    u8(0x0F);
    u8(0x2A);
    modrmRR(xidx(dst), idx(src));
    symClobberXmm(dst);
}

void Emitter::cvttsd2si32(Reg dst, Xmm src) {
    // F2 REX(no W) 0F 2C /r — truncate to 32-bit integer
    u8(0xF2);
    rex(false, ext(idx(dst)), false, ext(xidx(src)));
    u8(0x0F);
    u8(0x2C);
    modrmRR(idx(dst), xidx(src));
    symClobberReg(dst);
}

} // namespace xyo::native
