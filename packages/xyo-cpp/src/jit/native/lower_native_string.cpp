// xyo-cpp: native lowering — 文字列 op（join/letterof/strlen/strcontains）と時計系.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"

namespace xyo::native {

bool Lowerer::emitStringOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.days2000" || n == "xyo.timer") {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym(n == "xyo.timer" ? (void*)&xyo_timer
                                 : (void*)&xyo_sns_dayssince2000_f64);
        callSym((void*)&xyo_num);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.letterof") {
        // ASCII flat-string fast path (same contract as LLVM lowering):
        // numeric index && tagged non-empty flat Utf16 string && 1<=idx<=len
        // && unit<0x80 -> shared ASCII cache value directly.
        Emitter::Label slow = e().newLabel();
        Emitter::Label join = e().newLabel();
        Emitter::Label notTag = e().newLabel();
        const int32_t cacheSlot = allocSlot();

        ldI(op.operands[0], Reg::rax);
        // isNum: (((lb>>48)&0xFFF8)!=0x7FF8) || lb==kNan
        e().movRR(Reg::r8, Reg::rax);
        e().shrImm(Reg::r8, 48);
        e().andImm(Reg::r8, 0xFFF8);
        e().cmpImm(Reg::r8, 0x7FF8);
        e().jcc(Cond::ne, notTag);
        e().movImm64(Reg::rcx, static_cast<int64_t>(val::kNan));
        e().cmpRR(Reg::rax, Reg::rcx);
        e().jcc(Cond::ne, slow);
        e().bind(notTag);
        // str is non-empty tagged string
        ldI(op.operands[1], Reg::r9);
        e().movRR(Reg::r10, Reg::r9);
        e().shrImm(Reg::r10, 48);
        e().cmpImm(Reg::r10, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movImm64(Reg::r11, static_cast<int64_t>(val::kPtrMask));
        e().andRR(Reg::r9, Reg::r11);  // SStr*
        // flat UTF-16 only (composite / latin1 -> helper)
        e().movMR32(Reg::r8, Reg::r9,
                    static_cast<int32_t>(offsetof(SStr, flags)));
        e().andImm(Reg::r8, SStr::kConsFlag | SStr::kAppendFlag |
                               SStr::kLatin1Flag);
        e().jcc(Cond::ne, slow);
        // numeric index -> truncated integer, then reject NaN / out of range
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().ucomisd(Xmm::xmm0, Xmm::xmm0);
        e().jcc(Cond::p, slow);
        e().cvttsd2si(Reg::r8, Xmm::xmm0);
        e().subImm(Reg::r8, 1);        // 0-based
        e().movMR32(Reg::rdx, Reg::r9,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().cmpRR(Reg::r8, Reg::rdx);
        e().jcc(Cond::ae, slow);
        // load UTF-16 unit at SStr + sizeof(SStr) + i0*2
        e().movRR(Reg::r10, Reg::r9);
        e().addImm(Reg::r10, static_cast<int32_t>(sizeof(SStr)));
        e().movRR(Reg::rcx, Reg::r8);
        e().shlImm(Reg::rcx, 1);
        e().addRR(Reg::r10, Reg::rcx);
        e().movZX16MR(Reg::rcx, Reg::r10, 0);
        e().cmpImm(Reg::rcx, 128);
        e().jcc(Cond::ae, slow);
        // cache pointer (call clobbers scratch regs; index is in rcx)
        callSym((void*)&xyo_ascii_cache);
        e().movRM(Reg::rbp, cacheSlot, Reg::rax);
        e().movMR(Reg::rax, Reg::rbp, cacheSlot);
        e().movMRIdx(Reg::rcx, Reg::rax, Reg::rcx, 0);
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kTagStr));
        e().orRR(Reg::rcx, Reg::rax);
        e().movRR(Reg::rax, Reg::rcx);
        e().jmp(join);
        e().bind(slow);
        ldI(op.operands[0], Reg::rdi);
        ldI(op.operands[1], Reg::rsi);
        callSym((void*)&xyo_letterof);
        e().bind(join);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.strcontains") {
        // Fast path for contains(flat_ascii_haystack, one-char_flat_needle),
        // which dominates string decoding loops. Non-ASCII, multi-char,
        // composite/latin1 or non-string operands fall back to the helper.
        Emitter::Label slow = e().newLabel();
        Emitter::Label join = e().newLabel();
        Emitter::Label loop = e().newLabel();
        Emitter::Label notFound = e().newLabel();
        Emitter::Label found = e().newLabel();
        const uint32_t compMask =
            SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;

        ldI(op.operands[0], Reg::rax);
        e().movRR(Reg::r8, Reg::rax);
        e().shrImm(Reg::r8, 48);
        e().cmpImm(Reg::r8, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movImm64(Reg::r9, static_cast<int64_t>(val::kPtrMask));
        e().andRR(Reg::rax, Reg::r9);  // hay ptr in rax
        e().movMR32(Reg::r8, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, flags)));
        e().andImm(Reg::r8, compMask);
        e().jcc(Cond::ne, slow);
        e().movMR32(Reg::r9, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().movRR(Reg::r10, Reg::rax); // r10 = hay ptr, r9 = hay len

        ldI(op.operands[1], Reg::rax);
        e().movRR(Reg::r8, Reg::rax);
        e().shrImm(Reg::r8, 48);
        e().cmpImm(Reg::r8, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movImm64(Reg::r11, static_cast<int64_t>(val::kPtrMask));
        e().andRR(Reg::rax, Reg::r11); // needle ptr in rax
        e().movMR32(Reg::r8, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, flags)));
        e().andImm(Reg::r8, compMask);
        e().jcc(Cond::ne, slow);
        e().movMR32(Reg::rdx, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().cmpImm(Reg::rdx, 1);
        e().jcc(Cond::ne, slow);
        e().lea(Reg::rax, Reg::rax, static_cast<int32_t>(sizeof(SStr)));
        e().movZX16MR(Reg::rdx, Reg::rax, 0); // needle char in rdx
        e().cmpImm(Reg::rdx, 128);
        e().jcc(Cond::ae, slow);
        // fold needle A-Z -> a-z
        Emitter::Label nSkip = e().newLabel();
        e().cmpImm(Reg::rdx, 'A');
        e().jcc(Cond::b, nSkip);
        e().cmpImm(Reg::rdx, 'Z');
        e().jcc(Cond::a, nSkip);
        e().addImm(Reg::rdx, 32);
        e().bind(nSkip);

        e().xorRR(Reg::r8, Reg::r8); // i = 0
        e().bind(loop);
        e().cmpRR(Reg::r8, Reg::r9);
        e().jcc(Cond::ae, notFound);
        e().lea(Reg::r11, Reg::r10, static_cast<int32_t>(sizeof(SStr)));
        e().movRR(Reg::rcx, Reg::r8);
        e().shlImm(Reg::rcx, 1);
        e().addRR(Reg::r11, Reg::rcx);
        e().movZX16MR(Reg::rcx, Reg::r11, 0);
        e().cmpImm(Reg::rcx, 128);
        e().jcc(Cond::ae, slow);
        Emitter::Label cSkip = e().newLabel();
        e().cmpImm(Reg::rcx, 'A');
        e().jcc(Cond::b, cSkip);
        e().cmpImm(Reg::rcx, 'Z');
        e().jcc(Cond::a, cSkip);
        e().addImm(Reg::rcx, 32);
        e().bind(cSkip);
        e().cmpRR(Reg::rcx, Reg::rdx);
        e().jcc(Cond::e, found);
        e().addImm(Reg::r8, 1);
        e().jmp(loop);
        e().bind(found);
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kTrue));
        e().jmp(join);
        e().bind(notFound);
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kFalse));
        e().jmp(join);
        e().bind(slow);
        ldI(op.operands[0], Reg::rdi);
        ldI(op.operands[1], Reg::rsi);
        callSym((void*)&xyo_strcontains);
        e().bind(join);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.join" || n == "xyo.strlen") {
        void* sym = nullptr;
        if (n == "xyo.join") {
            const mlir::Value& rhs = op.operands[1];
            const bool rhsLiteral =
                rhs.op && rhs.op->name == "xyo.const" &&
                (static_cast<uint64_t>(rhs.op->attrInt("bits")) >> 48) ==
                    (static_cast<uint64_t>(val::kTagStr) >> 48);
            sym = rhsLiteral ? (void*)&xyo_join_suffix : (void*)&xyo_join;
        } else {
            sym = (void*)&xyo_strlen;
        }
        ldI(op.operands[0], Reg::rdi);
        if (op.operands.size() > 1)
            ldI(op.operands[1], Reg::rsi);
        callSym(sym);
        storeResult(op.result(0));
        return true;
    }
    return false;
}

} // namespace xyo::native

