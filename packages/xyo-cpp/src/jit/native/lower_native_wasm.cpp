// xyo-cpp: xyo dialect → WebAssembly lowering。
//
// これは src/jit/native/lower_native* の x86-64 直接 lowering と同じ
// 「xyo dialect を最終命令へ直接下ろす」系統の WASM 版。既存の
// src/wasm/wasm_compile.cpp（Scratch 専用 AST）ではなく mlir::Module を
// 入力にする。実行 ABI は browser WASM HotSpot と同じで、生成関数は
//   f(i32 slots) -> i32    0=completed / 1=rollback
// slots[0,n) に scalar variable の exact tagged Value を置く。
// すべての変数書き込みは private slots への書き込みなので、bail した
// 場合はホスト側トランザクションが自動的に破棄する。
#include "lower_native_wasm.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "../../core/cast.hpp"
#include "../../core/value.hpp"
#include "../../mlir/ir.hpp"
#include "../../wasm/wasm_emit.hpp"

namespace xyo::native {
namespace {

constexpr uint32_t kSlotBytes = 8;
constexpr int32_t kMaxWarpIterations = 4096;

using mlir::Block;
using mlir::Op;
using mlir::Type;
using mlir::TypeKind;
using mlir::Value;

std::string valueTypeName(const Value& v) {
    return std::string(v.type.name());
}

struct Scan {
    std::vector<std::string> slotIds;
    std::unordered_map<std::string, uint32_t> index;
    std::set<uint32_t> written;

    void variable(const Op& op, bool write) {
        const std::string id(op.attrStr("id"));
        if (id.empty()) return;
        auto it = index.find(id);
        uint32_t slot;
        if (it == index.end()) {
            slot = static_cast<uint32_t>(slotIds.size());
            index[id] = slot;
            slotIds.push_back(id);
        } else {
            slot = it->second;
        }
        if (write) written.insert(slot);
    }

    void block(Block* b) {
        if (!b) return;
        for (Op* op : b->ops) {
            if (op->name == "xyo.getvar") variable(*op, false);
            else if (op->name == "xyo.setvar") variable(*op, true);
            for (const auto& r : op->regions)
                if (r) block(r->entry());
        }
    }
};

class Gen {
public:
    Gen(mlir::Module& source, mlir::Module::Function& fn,
        std::vector<std::string> slots, const std::set<uint32_t>& written)
        : source_(source), fn_(fn), slotIds_(std::move(slots)) {
        for (uint32_t i = 0; i < slotIds_.size(); ++i)
            slotIndex_[slotIds_[i]] = i;
        writableSlots_.assign(slotIds_.size(), 0);
        for (uint32_t slot : written)
            if (slot < writableSlots_.size()) writableSlots_[slot] = 2;

        const uint32_t helperType = out_.type(
            {wasm::ValType::I32, wasm::ValType::I32, wasm::ValType::I32},
            {wasm::ValType::I32});
        out_.importMemory("env", "memory", 1);
        hostHelper_ = out_.importFunc("env", "h", helperType);
        const uint32_t entryType = out_.type(
            {wasm::ValType::I32}, {wasm::ValType::I32});
        entryFunc_ = out_.addFunc(entryType);
        out_.exportFunc("f", entryFunc_);
        code_ = &out_.code(entryFunc_);

        // wasm 引数 0 = slots。以後のローカルは 1 から。
        bitsLocal_ = nextLocal(wasm::ValType::I64);
        numLocal_ = nextLocal(wasm::ValType::F64);
        tmpLocal_ = nextLocal(wasm::ValType::F64);
        fuelLocal_ = nextLocal(wasm::ValType::I32);
        c().i32Const(kMaxWarpIterations);
        c().localSet(fuelLocal_);
    }

    NativeWasmLowered run() {
        NativeWasmLowered out;
        lowerBlock(*fn_.body);
        if (!error_.empty()) {
            out.error = std::move(error_);
            return out;
        }
        c().i32Const(0);
        c().end();
        out.ok = true;
        out.bytes = out_.finish();
        out.slotIds = slotIds_;
        out.writableSlots = std::move(writableSlots_);
        out.usesStringHost = usedHost_;
        return out;
    }

private:
    using Key = std::tuple<uint8_t, uintptr_t, uint32_t>;

    mlir::Module& source_;
    mlir::Module::Function& fn_;
    wasm::Module out_;
    wasm::Code* code_ = nullptr;
    uint32_t hostHelper_ = 0;
    uint32_t entryFunc_ = 0;
    uint32_t nextLocalIndex_ = 1;
    uint32_t bitsLocal_ = 0;
    uint32_t numLocal_ = 0;
    uint32_t tmpLocal_ = 0;
    uint32_t fuelLocal_ = 0;
    std::vector<std::string> slotIds_;
    std::unordered_map<std::string, uint32_t> slotIndex_;
    std::vector<uint8_t> writableSlots_;
    std::map<Key, uint32_t> locals_;
    std::map<Key, wasm::ValType> localTypes_;
    std::map<const Op*, uint32_t> repeatRemaining_;
    std::vector<uint32_t> copyTempsI64_;
    std::vector<uint32_t> copyTempsF64_;
    std::vector<uint32_t> copyTempsI32_;
    std::string error_;
    bool usedHost_ = false;

    wasm::Code& c() { return *code_; }

    uint32_t nextLocal(wasm::ValType type) {
        c().local(type);
        return nextLocalIndex_++;
    }

    void fail(const Op& op, const std::string& why) {
        if (error_.empty())
            error_ = op.name + ": " + why;
    }

    void fail(const std::string& why) {
        if (error_.empty()) error_ = why;
    }

    void bail() {
        c().i32Const(1);
        c().return_();
    }

    static Key keyOf(const Value& v) {
        if (v.op)
            return {1, reinterpret_cast<uintptr_t>(v.op), v.index};
        return {2, reinterpret_cast<uintptr_t>(v.block), v.argIndex};
    }

    static wasm::ValType wasmType(Type t) {
        switch (t.kind) {
        case TypeKind::F64: return wasm::ValType::F64;
        case TypeKind::Bool:
        case TypeKind::I32: return wasm::ValType::I32;
        default: return wasm::ValType::I64;
        }
    }

    uint32_t localFor(const Value& v) {
        const Key key = keyOf(v);
        auto it = locals_.find(key);
        if (it != locals_.end()) return it->second;
        const uint32_t local = nextLocal(wasmType(v.type));
        locals_[key] = local;
        localTypes_[key] = wasmType(v.type);
        return local;
    }

    wasm::ValType localType(const Value& v) {
        return wasmType(v.type);
    }

    bool unsupportedValue(const Value& v) {
        if (!v.valid()) {
            fail("invalid SSA value");
            return true;
        }
        if (v.isBlockArg() && v.block == fn_.body) {
            fail("JitCtx argument is not available in the WASM slot ABI");
            return true;
        }
        return false;
    }

    // SSA value をその型のままスタックへ載せる。
    void emitValue(const Value& v) {
        if (unsupportedValue(v)) {
            neutralValue(v.type);
            return;
        }
        c().localGet(localFor(v));
    }

    void neutralValue(Type type) {
        switch (type.kind) {
        case TypeKind::F64: c().f64Const(0.0); break;
        case TypeKind::Bool:
        case TypeKind::I32: c().i32Const(0); break;
        default: c().i64Const(0); break;
        }
    }

    void storeResult(const Value& v) {
        if (unsupportedValue(v)) {
            c().drop();
            return;
        }
        c().localSet(localFor(v));
    }

    uint32_t scratchOffset() const {
        // [slotIds.size()] は repeat capture、さらに 2 語が host scratch。
        // hot_jit.cpp は slotIds+3 語を確保する。
        return static_cast<uint32_t>((slotIds_.size() + 1) * kSlotBytes);
    }

    void hostCall(int32_t id, int32_t mode = 0) {
        usedHost_ = true;
        const uint32_t scratch = scratchOffset();
        c().i32Const(id);
        c().localGet(0);
        c().i32Const(static_cast<int32_t>(scratch));
        c().i32Add();
        c().i32Const(mode);
        c().call(hostHelper_);
        // env.h は 0=success、非 0=failure。failure ならトランザクションを
        // 丸ごと rollback し、interpreter が同じ場所から実行し直す。
        c().if_();
        bail();
        c().end();
    }

    void emitNumericBitsGuard() {
        // bitsLocal_ が Scratch number であること。kNan も数値。
        c().localGet(bitsLocal_);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0xFFF8);
        c().i64And();
        c().i64Const(0x7FF8);
        c().i64Eq();
        c().i32Eqz();
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().i64Eq();
        c().i32Or();
        c().i32Eqz();
        c().if_();
        bail();
        c().end();
    }

    // f64 入力を 1 つ消費し、NaN を 0 にする（Scratch Cast.toNumber）。
    void nanToZero() {
        c().localSet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().f64Const(0.0);
        c().localGet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().f64Eq();
        c().select();
    }

    // f64 入力を 1 つ消費し、canonical NaN に正規化した tagged bits を返す。
    void canonicalBoxedFromF64() {
        c().localSet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().f64Ne();
        c().if_();
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().localSet(bitsLocal_);
        c().else_();
        c().localGet(tmpLocal_);
        c().i64ReinterpretF64();
        c().localSet(bitsLocal_);
        c().end();
        c().localGet(bitsLocal_);
    }

    // f64 入力を 1 つ消費し、canonical NaN へ揃えた f64 を返す。
    void canonicalF64() {
        c().localSet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().f64Ne();
        c().if_();
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().f64ReinterpretI64();
        c().localSet(numLocal_);
        c().else_();
        c().localGet(tmpLocal_);
        c().localSet(numLocal_);
        c().end();
        c().localGet(numLocal_);
    }

    // bitsLocal_ の tagged value を Scratch ToNumber する。heap string は
    // 正確さのため env.h id=5 のホスト UTF-16 parser を使う。
    void emitImmediateToNumber() {
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kTrue));
        c().i64Eq();
        c().if_();
        c().f64Const(1.0);
        c().localSet(numLocal_);
        c().else_();

        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kFalse));
        c().i64Eq();
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kEmptyStr));
        c().i64Eq();
        c().i32Or();
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kUndefined));
        c().i64Eq();
        c().i32Or();
        c().localGet(bitsLocal_);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FFA);
        c().i64Eq();
        c().i32Or();
        c().if_();
        c().f64Const(0.0);
        c().localSet(numLocal_);
        c().else_();

        c().localGet(bitsLocal_);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        const uint32_t scratch = scratchOffset();
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, scratch);
        hostCall(5);
        c().localGet(0);
        c().f64Load(3, scratch);
        c().localSet(numLocal_);
        c().else_();
        emitNumericBitsGuard();
        c().localGet(bitsLocal_);
        c().f64ReinterpretI64();
        nanToZero();
        c().localSet(numLocal_);
        c().end();
        c().end();
        c().end();
        c().localGet(numLocal_);
    }

    bool constBits(const Value& v, uint64_t* bits) const {
        if (!v.op || v.op->name != "xyo.const") return false;
        const mlir::Attr* a = v.op->attr("bits");
        if (!a || !a->isInt()) return false;
        *bits = static_cast<uint64_t>(a->i);
        return true;
    }

    // Value を Scratch ToNumber した f64 を返す。
    void emitNumber(const Value& v) {
        if (!error_.empty()) {
            c().f64Const(0.0);
            return;
        }
        if (v.type == Type::f64()) {
            emitValue(v);
            nanToZero();
            return;
        }
        if (v.type == Type::boolean()) {
            emitValue(v);
            c().if_();
            c().f64Const(1.0);
            c().localSet(numLocal_);
            c().else_();
            c().f64Const(0.0);
            c().localSet(numLocal_);
            c().end();
            c().localGet(numLocal_);
            return;
        }
        if (v.type == Type::i32()) {
            emitValue(v);
            c().f64ConvertI32S();
            return;
        }
        if (v.type == Type::i64()) {
            emitValue(v);
            c().f64ConvertI64S();
            return;
        }
        uint64_t bits = 0;
        if (constBits(v, &bits)) {
            const xyo::Value constant{bits};
            c().f64Const(cast::toNumber(constant));
            return;
        }
        emitTagged(v);
        c().localSet(bitsLocal_);
        emitImmediateToNumber();
    }

    // 任意の SSA value を exact tagged Scratch bits (i64) へ変換する。
    void emitTagged(const Value& v) {
        if (v.type == Type::value()) {
            emitValue(v);
            return;
        }
        if (v.type == Type::f64()) {
            emitValue(v);
            canonicalBoxedFromF64();
            return;
        }
        if (v.type == Type::boolean()) {
            c().i64Const(static_cast<int64_t>(val::kTrue));
            c().i64Const(static_cast<int64_t>(val::kFalse));
            emitValue(v);
            c().select();
            return;
        }
        if (v.type == Type::i32()) {
            emitValue(v);
            c().f64ConvertI32S();
            canonicalBoxedFromF64();
            return;
        }
        if (v.type == Type::i64()) {
            emitValue(v);
            c().f64ConvertI64S();
            canonicalBoxedFromF64();
            return;
        }
        fail("unsupported SSA type for tagged conversion: " + valueTypeName(v));
        c().i64Const(static_cast<int64_t>(val::kUndefined));
    }

    void emitBool(const Value& v) {
        if (v.type == Type::boolean()) {
            emitValue(v);
            return;
        }
        if (v.type == Type::i32()) {
            emitValue(v);
            return;
        }
        if (v.type == Type::f64()) {
            // JS Boolean(number): 0/-0/NaN は false。f64Ne だけだと
            // NaN != 0 が true になるため、ordered 検査も必要。
            const uint32_t number = nextLocal(wasm::ValType::F64);
            emitValue(v);
            c().localSet(number);
            c().localGet(number);
            c().f64Const(0.0);
            c().f64Ne();
            c().localGet(number);
            c().localGet(number);
            c().f64Eq();
            c().i32And();
            return;
        }
        uint64_t bits = 0;
        if (constBits(v, &bits)) {
            const xyo::Value constant{bits};
            c().i32Const(cast::toBoolean(constant) ? 1 : 0);
            return;
        }
        const uint32_t scratch = scratchOffset();
        emitTagged(v);
        c().localSet(bitsLocal_);
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, scratch);
        hostCall(22);
        c().localGet(0);
        c().f64Load(3, scratch);
        c().f64Const(0.0);
        c().f64Ne();
    }

    void emitRawSlotLoad(uint32_t slot) {
        c().localGet(0);
        c().i64Load(3, slot * kSlotBytes);
    }

    void emitRawSlotStore(uint32_t slot) {
        // 先行して bitsLocal_ に入れた exact tagged bits を書く。
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, slot * kSlotBytes);
    }

    uint32_t slotFor(const Op& op) {
        const std::string id(op.attrStr("id"));
        auto it = slotIndex_.find(id);
        if (it == slotIndex_.end()) {
            fail(op, "variable was not present in the pre-scan");
            return 0;
        }
        return it->second;
    }

    void emitTaggedBinaryHost(const Op& op, int32_t helper, int32_t mode,
                              bool returnsFloat) {
        if (op.operands.size() < 2) {
            fail(op, "binary host op needs two operands");
            neutralValue(op.resultTypes.empty() ? Type::value()
                                                : op.resultTypes[0]);
            return;
        }
        const uint32_t left = nextLocal(wasm::ValType::I64);
        const uint32_t right = nextLocal(wasm::ValType::I64);
        emitTagged(op.operands[0]);
        c().localSet(left);
        emitTagged(op.operands[1]);
        c().localSet(right);
        const uint32_t scratch = scratchOffset();
        c().localGet(0);
        c().localGet(left);
        c().i64Store(3, scratch);
        c().localGet(0);
        c().localGet(right);
        c().i64Store(3, scratch + 8);
        hostCall(helper, mode);
        c().localGet(0);
        if (returnsFloat) c().f64Load(3, scratch);
        else c().i64Load(3, scratch);
    }

    void emitBoxedArithmetic(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "arithmetic needs two operands");
            c().i64Const(0);
            return;
        }
        emitNumber(op.operands[0]);
        emitNumber(op.operands[1]);
        if (op.name == "xyo.add") c().f64Add();
        else if (op.name == "xyo.sub") c().f64Sub();
        else if (op.name == "xyo.mul") c().f64Mul();
        else c().f64Div();
        canonicalBoxedFromF64();
    }

    void emitF64Arithmetic(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "f64 arithmetic needs two operands");
            c().f64Const(0.0);
            return;
        }
        emitNumber(op.operands[0]);
        emitNumber(op.operands[1]);
        if (op.name == "xyo.add.f") c().f64Add();
        else if (op.name == "xyo.sub.f") c().f64Sub();
        else if (op.name == "xyo.mul.f") c().f64Mul();
        else c().f64Div();
        canonicalF64();
    }

    void emitBoxedModulo(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "xyo.mod needs two operands");
            c().i64Const(0);
            return;
        }
        const uint32_t left = nextLocal(wasm::ValType::F64);
        const uint32_t right = nextLocal(wasm::ValType::F64);
        emitNumber(op.operands[0]);
        c().localSet(left);
        emitNumber(op.operands[1]);
        c().localSet(right);
        const uint32_t scratch = scratchOffset();
        c().localGet(0);
        c().localGet(left);
        c().f64Store(3, scratch);
        c().localGet(0);
        c().localGet(right);
        c().f64Store(3, scratch + 8);
        hostCall(3);
        c().localGet(0);
        c().f64Load(3, scratch);
        canonicalBoxedFromF64();
    }

    void emitMathOp(const Op& op, bool boxed) {
        if (op.operands.empty()) {
            fail(op, "mathop needs one operand");
            neutralValue(op.resultTypes.empty() ? Type::value()
                                                : op.resultTypes[0]);
            return;
        }
        const int64_t fn = op.attrInt("op", -1);
        if (fn < 0 || fn > 13) {
            fail(op, "bad mathop selector");
            neutralValue(op.resultTypes.empty() ? Type::value()
                                                : op.resultTypes[0]);
            return;
        }
        const uint32_t input = nextLocal(wasm::ValType::F64);
        emitNumber(op.operands[0]);
        c().localSet(input);
        const uint32_t scratch = scratchOffset();
        c().localGet(0);
        c().localGet(input);
        c().f64Store(3, scratch);
        hostCall(4, static_cast<int32_t>(fn));
        c().localGet(0);
        c().f64Load(3, scratch);
        if (boxed) canonicalBoxedFromF64();
        else canonicalF64();
    }

    // ES Math.round。xyo_round/jsRound と同じ境界処理。
    void emitRoundF64() {
        const uint32_t x = nextLocal(wasm::ValType::F64);
        const uint32_t out = nextLocal(wasm::ValType::F64);
        c().localSet(x);

        // NaN/Inf/±0 はそのまま。NaN 判定を先に置く。
        c().localGet(x);
        c().localGet(x);
        c().f64Ne();
        c().localGet(x);
        c().f64Abs();
        c().f64Const(INFINITY);
        c().f64Eq();
        c().i32Or();
        c().localGet(x);
        c().f64Const(0.0);
        c().f64Eq();
        c().i32Or();
        c().if_();
        c().localGet(x);
        c().localSet(out);
        c().else_();
        c().localGet(x);
        c().f64Const(0.0);
        c().f64Gt();
        c().localGet(x);
        c().f64Const(0.5);
        c().f64Lt();
        c().i32And();
        c().if_();
        c().f64Const(0.0);
        c().localSet(out);
        c().else_();
        c().localGet(x);
        c().f64Const(0.0);
        c().f64Lt();
        c().localGet(x);
        c().f64Const(-0.5);
        c().f64Ge();
        c().i32And();
        c().if_();
        c().f64Const(-0.0);
        c().localSet(out);
        c().else_();
        c().localGet(x);
        c().f64Abs();
        c().f64Const(4503599627370496.0);  // 2^52
        c().f64Ge();
        c().if_();
        c().localGet(x);
        c().localSet(out);
        c().else_();
        c().localGet(x);
        c().f64Const(0.5);
        c().f64Add();
        c().f64Floor();
        c().localSet(out);
        c().end();
        c().end();
        c().end();
        c().end();
        c().localGet(out);
    }

    void emitCompare(const Op& op) {
        int32_t mode = 0;
        if (op.name == "xyo.gt") mode = 1;
        else if (op.name == "xyo.eq") mode = 2;
        emitTaggedBinaryHost(op, 17, mode, true);
        c().f64Const(0.0);
        c().f64Ne();
    }

    void emitExactComparePred(const Op& op, int64_t pred) {
        // env.h compare mode は lt/gt/eq の3種。le/ge/ne は純粋な host
        // compare の合成で落とす（間違った字句比較を WASM 側で複製しない）。
        auto one = [&](int32_t mode) {
            emitTaggedBinaryHost(op, 17, mode, true);
            c().f64Const(0.0);
            c().f64Ne();
        };
        switch (pred) {
        case 0: one(0); return;
        case 1: one(1); return;
        case 4: one(2); return;
        case 2: {
            const uint32_t lt = nextLocal(wasm::ValType::I32);
            one(0);
            c().localSet(lt);
            one(2);
            c().localGet(lt);
            c().i32Or();
            return;
        }
        case 3: {
            const uint32_t gt = nextLocal(wasm::ValType::I32);
            one(1);
            c().localSet(gt);
            one(2);
            c().localGet(gt);
            c().i32Or();
            return;
        }
        case 5:
            one(2);
            c().i32Eqz();
            return;
        default:
            fail(op, "bad comparison predicate");
            c().i32Const(0);
            return;
        }
    }

    void emitCmpF(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "cmp.f needs two operands");
            c().i32Const(0);
            return;
        }
        emitNumber(op.operands[0]);
        emitNumber(op.operands[1]);
        switch (op.attrInt("pred", -1)) {
        case 0: c().f64Lt(); break;
        case 1: c().f64Gt(); break;
        case 2: c().f64Le(); break;
        case 3: c().f64Ge(); break;
        case 4: c().f64Eq(); break;
        case 5: c().f64Ne(); break;
        default:
            fail(op, "bad cmp.f predicate");
            c().drop();
            c().drop();
            c().i32Const(0);
            break;
        }
    }


    void emitCmpI(const Op& op) {
        if (op.operands.size() < 2 ||
            op.operands[0].type != Type::i32() ||
            op.operands[1].type != Type::i32()) {
            fail(op, "cmp.i currently supports i32 operands");
            c().i32Const(0);
            return;
        }
        emitValue(op.operands[0]);
        emitValue(op.operands[1]);
        switch (op.attrInt("pred", -1)) {
        case 0: c().i32LtS(); break;
        case 1: c().i32GtS(); break;
        case 2: c().i32LeS(); break;
        case 3: c().i32GeS(); break;
        case 4: c().i32Eq(); break;
        case 5: c().i32Ne(); break;
        default:
            fail(op, "bad cmp.i predicate");
            c().drop();
            c().drop();
            c().i32Const(0);
            break;
        }
    }

    void emitIntArithmetic(const Op& op) {
        if (op.operands.size() < 2 ||
            op.operands[0].type != Type::i32() ||
            op.operands[1].type != Type::i32()) {
            fail(op, "integer arithmetic currently supports i32 operands");
            c().i32Const(0);
            return;
        }
        emitValue(op.operands[0]);
        emitValue(op.operands[1]);
        if (op.name == "xyo.add.i") c().i32Add();
        else if (op.name == "xyo.sub.i") c().i32Sub();
        else c().i32Mul();
    }

    void emitIntDivMod(const Op& op) {
        if (op.operands.size() < 2 ||
            op.operands[0].type != Type::i32() ||
            op.operands[1].type != Type::i32()) {
            fail(op, "integer div/mod currently supports i32 operands");
            c().i32Const(0);
            return;
        }
        const uint32_t left = nextLocal(wasm::ValType::I32);
        const uint32_t right = nextLocal(wasm::ValType::I32);
        emitValue(op.operands[0]);
        c().localSet(left);
        emitValue(op.operands[1]);
        c().localSet(right);
        // WASM traps are process-visible exceptions, not HotCode rollback
        // statuses. Division by zero / signed INT_MIN / -1 is therefore a
        // guard failure and the interpreter retries exactly.
        const bool unsignedMod = op.name == "xyo.mod.i" &&
            op.attrInt("subk", -1) == -2;
        c().localGet(right);
        c().i32Eqz();
        if (!unsignedMod) {
            c().localGet(left);
            c().i32Const(static_cast<int32_t>(0x80000000u));
            c().i32Eq();
            c().localGet(right);
            c().i32Const(-1);
            c().i32Eq();
            c().i32And();
            c().i32Or();
        }
        c().if_();
        bail();
        c().end();
        c().localGet(left);
        c().localGet(right);
        if (op.name == "xyo.div.i") {
            c().i32DivS();
            return;
        }
        if (unsignedMod) {
            // promoter の区間証明付き unsigned remainder（LLVM URem と同じ）。
            c().i32RemU();
            return;
        }
        c().i32RemS();
        const uint32_t rem = nextLocal(wasm::ValType::I32);
        c().localSet(rem);
        // Scratch mod is floor remainder: negative signed remainder gets
        // the divisor added (same correction as native/LLVM lowering).
        c().localGet(rem);
        c().localGet(right);
        c().i32Add();
        c().localGet(rem);
        c().localGet(rem);
        c().i32Const(0);
        c().i32LtS();
        c().select();
    }

    uint32_t copyTemp(wasm::ValType type, size_t index) {
        auto allocate = [&](std::vector<uint32_t>& temps, wasm::ValType t) {
            while (temps.size() <= index) temps.push_back(nextLocal(t));
            return temps[index];
        };
        if (type == wasm::ValType::F64) return allocate(copyTempsF64_, type);
        if (type == wasm::ValType::I32) return allocate(copyTempsI32_, type);
        return allocate(copyTempsI64_, type);
    }

    void parallelCopy(const std::vector<Value>& srcs,
                      const std::vector<Value>& dsts) {
        const size_t n = std::min(srcs.size(), dsts.size());
        for (size_t i = 0; i < n; ++i) {
            if (srcs[i].type != dsts[i].type) {
                fail("parallel copy type mismatch");
                return;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            emitValue(srcs[i]);
            c().localSet(copyTemp(localType(srcs[i]), i));
        }
        for (size_t i = 0; i < n; ++i) {
            const wasm::ValType t = localType(dsts[i]);
            uint32_t temp = 0;
            if (t == wasm::ValType::F64) temp = copyTempsF64_[i];
            else if (t == wasm::ValType::I32) temp = copyTempsI32_[i];
            else temp = copyTempsI64_[i];
            c().localGet(temp);
            c().localSet(localFor(dsts[i]));
        }
    }

    void lowerTerminatorCopies(Block* block, Op& owner) {
        Op* term = block && !block->ops.empty() ? block->ops.back() : nullptr;
        if (!term || term->name != "xyo.yield") return;
        std::vector<Value> dsts;
        for (size_t i = 0; i < owner.resultTypes.size(); ++i)
            dsts.push_back(owner.result(static_cast<uint32_t>(i)));
        parallelCopy(term->operands, dsts);
    }

    void emitIf(Op& op) {
        if (op.operands.empty() || op.regions.size() != 2 ||
            !op.region(0)->entry() || !op.region(1)->entry()) {
            fail(op, "malformed xyo.if");
            return;
        }
        emitBool(op.operands[0]);
        c().if_();
        lowerBlock(*op.region(0)->entry());
        lowerTerminatorCopies(op.region(0)->entry(), op);
        c().else_();
        lowerBlock(*op.region(1)->entry());
        lowerTerminatorCopies(op.region(1)->entry(), op);
        c().end();
    }

    void emitRepeat(Op& op) {
        if (op.operands.empty() || op.regions.size() != 1 ||
            !op.region(0)->entry()) {
            fail(op, "malformed xyo.repeat");
            return;
        }
        // WASM は fiber/yield できない。warp repeat だけを bounded atomic
        // region として実行し、4096 反復を超えたら rollback → interpreter。
        if (op.attrInt("warp") == 0) {
            fail(op, "non-warp repeat requires scheduler yields");
            return;
        }
        Block* body = op.region(0)->entry();
        if (body->args.size() + 1 != op.operands.size() &&
            !(body->args.empty() && op.operands.size() == 1)) {
            fail(op, "repeat phi arity mismatch");
            return;
        }
        uint32_t remaining = 0;
        auto existing = repeatRemaining_.find(&op);
        if (existing == repeatRemaining_.end()) {
            remaining = nextLocal(wasm::ValType::F64);
            repeatRemaining_[&op] = remaining;
        } else {
            remaining = existing->second;
        }
        emitNumber(op.operands[0]);
        c().localSet(remaining);

        std::vector<Value> initial;
        for (size_t i = 1; i < op.operands.size(); ++i)
            initial.push_back(op.operands[i]);
        parallelCopy(initial, body->args);

        c().block();
        c().loop();
        c().localGet(remaining);
        c().f64Const(0.5);
        c().f64Lt();
        c().brIf(1);

        c().localGet(fuelLocal_);
        c().i32Eqz();
        c().if_();
        bail();
        c().end();
        c().localGet(fuelLocal_);
        c().i32Const(1);
        c().i32Sub();
        c().localSet(fuelLocal_);

        lowerBlock(*body);
        Op* term = body->lastOp();
        if (!term || term->name != "xyo.yield") {
            fail(op, "repeat body must end with xyo.yield");
            c().end();
            c().end();
            return;
        }
        c().localGet(remaining);
        c().f64Const(1.0);
        c().f64Sub();
        c().localSet(remaining);
        parallelCopy(term->operands, body->args);
        c().br(0);
        c().end();
        c().end();

        // 最適化済み IR では repeat 自身が loop-carried 値を返す。
        std::vector<Value> results;
        for (size_t i = 0; i < op.resultTypes.size(); ++i)
            results.push_back(op.result(static_cast<uint32_t>(i)));
        parallelCopy(body->args, results);
    }

    void lowerBlock(Block& block) {
        for (Op* op : block.ops) {
            if (!error_.empty()) return;
            if (op->name == "xyo.yield" || op->name == "func.return")
                continue;
            emitOp(*op);
        }
    }

    void emitOp(Op& op) {
        const std::string& n = op.name;
        if (n == "xyo.const") {
            const mlir::Attr* bits = op.attr("bits");
            if (!bits || !bits->isInt()) {
                fail(op, "missing bits attribute");
                c().i64Const(0);
            } else if (!op.resultTypes.empty() &&
                       (op.resultTypes[0] == Type::boolean() ||
                        op.resultTypes[0] == Type::i32())) {
                // 最適化 pass は raw boolean/int 定数も xyo.const で表す
                // （例: bits=1 : !xyo.bool）。!xyo.value の tagged bits と
                // 混同しないよう結果型で分ける。
                c().i32Const(static_cast<int32_t>(bits->i));
            } else {
                c().i64Const(bits->i);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.const.f64") {
            const mlir::Attr* d = op.attr("d");
            if (!d) fail(op, "missing d attribute");
            c().f64Const(d && d->isDouble() ? d->d :
                         d && d->isInt() ? double(d->i) : 0.0);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.const.i") {
            c().i64Const(op.attrInt("v"));
            if (op.resultTypes.size() && op.resultTypes[0] == Type::i32()) {
                c().i32WrapI64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.getvar") {
            emitRawSlotLoad(slotFor(op));
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.setvar") {
            if (op.operands.empty()) {
                fail(op, "setvar needs one operand");
                return;
            }
            emitTagged(op.operands[0]);
            c().localSet(bitsLocal_);
            emitRawSlotStore(slotFor(op));
            return;
        }
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
            n == "xyo.div") {
            emitBoxedArithmetic(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
            n == "xyo.div.f") {
            emitF64Arithmetic(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mod") {
            emitBoxedModulo(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mod.f") {
            // Optimized numeric IR form: same host floor-modulo semantics,
            // but the SSA result remains raw f64.
            if (op.operands.size() < 2) {
                fail(op, "mod.f needs two operands");
                c().f64Const(0.0);
            } else {
                const uint32_t left = nextLocal(wasm::ValType::F64);
                const uint32_t right = nextLocal(wasm::ValType::F64);
                emitNumber(op.operands[0]);
                c().localSet(left);
                emitNumber(op.operands[1]);
                c().localSet(right);
                const uint32_t scratch = scratchOffset();
                c().localGet(0);
                c().localGet(left);
                c().f64Store(3, scratch);
                c().localGet(0);
                c().localGet(right);
                c().f64Store(3, scratch + 8);
                hostCall(3);
                c().localGet(0);
                c().f64Load(3, scratch);
                canonicalF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.round") {
            if (op.operands.empty()) {
                fail(op, "round needs one operand");
                c().i64Const(0);
            } else {
                emitNumber(op.operands[0]);
                emitRoundF64();
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.round.f") {
            if (op.operands.empty()) {
                fail(op, "round.f needs one operand");
                c().f64Const(0.0);
            } else {
                emitNumber(op.operands[0]);
                emitRoundF64();
                canonicalF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mathop") {
            emitMathOp(op, true);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mathop.f") {
            emitMathOp(op, false);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.add.i" || n == "xyo.sub.i" || n == "xyo.mul.i") {
            emitIntArithmetic(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.div.i" || n == "xyo.mod.i") {
            emitIntDivMod(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.lt" || n == "xyo.gt" || n == "xyo.eq") {
            emitCompare(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.cmp.f") {
            emitCmpF(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.cmp.i") {
            emitCmpI(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.cmp.guarded") {
            // operands[0:2] が exact tagged bits、残りは最適化用の f64 影。
            // WASM でも host compare が全型の Scratch 意味論を持つので、
            // 影を使わず exact bits だけで正確に比較する。
            if (op.operands.size() < 2) {
                fail(op, "cmp.guarded needs tagged operands");
                c().i32Const(0);
            } else {
                emitExactComparePred(op, op.attrInt("pred", -1));
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.from_int") {
            if (op.operands.empty()) {
                fail(op, "from_int needs one operand");
                c().f64Const(0.0);
            } else if (op.operands[0].type == Type::i32()) {
                emitValue(op.operands[0]);
                c().f64ConvertI32S();
            } else if (op.operands[0].type == Type::i64()) {
                emitValue(op.operands[0]);
                c().f64ConvertI64S();
            } else {
                fail(op, "from_int input is not integer SSA");
                c().f64Const(0.0);
            }
            if (!op.resultTypes.empty() && op.resultTypes[0] == Type::value())
                canonicalBoxedFromF64();
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.to_int") {
            if (op.operands.empty()) {
                fail(op, "to_int needs one operand");
                c().i32Const(0);
            } else {
                emitNumber(op.operands[0]);
                c().localSet(tmpLocal_);
                // Trapping conversion is not a rollback status, so reject
                // NaN and out-of-range inputs conservatively before trunc.
                c().localGet(tmpLocal_);
                c().localGet(tmpLocal_);
                c().f64Eq();
                c().localGet(tmpLocal_);
                c().f64Const(-2147483648.0);
                c().f64Ge();
                c().i32And();
                c().localGet(tmpLocal_);
                c().f64Const(2147483647.0);
                c().f64Le();
                c().i32And();
                c().i32Eqz();
                c().if_();
                bail();
                c().end();
                c().localGet(tmpLocal_);
                c().i32TruncF64S();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.truthy") {
            if (op.operands.empty()) {
                fail(op, "truthy needs one operand");
                c().i32Const(0);
            } else {
                emitBool(op.operands[0]);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.boolval") {
            if (op.operands.empty()) {
                fail(op, "boolval needs one operand");
                c().i64Const(static_cast<int64_t>(val::kFalse));
            } else {
                c().i64Const(static_cast<int64_t>(val::kTrue));
                c().i64Const(static_cast<int64_t>(val::kFalse));
                emitBool(op.operands[0]);
                c().select();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.and" || n == "xyo.band") {
            if (op.operands.size() < 2) {
                fail(op, "and needs two operands");
                c().i32Const(0);
            } else {
                emitBool(op.operands[0]);
                emitBool(op.operands[1]);
                c().i32And();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.or" || n == "xyo.bor") {
            if (op.operands.size() < 2) {
                fail(op, "or needs two operands");
                c().i32Const(0);
            } else {
                emitBool(op.operands[0]);
                emitBool(op.operands[1]);
                c().i32Or();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.not" || n == "xyo.bnot") {
            if (op.operands.empty()) {
                fail(op, "not needs one operand");
                c().i32Const(0);
            } else {
                emitBool(op.operands[0]);
                c().i32Eqz();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.to_num" || n == "xyo.to_num.d") {
            if (op.operands.empty()) {
                fail(op, "to_num needs one operand");
                c().f64Const(0.0);
            } else {
                emitNumber(op.operands[0]);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.from_num" || n == "xyo.box.f") {
            if (op.operands.empty()) {
                fail(op, "from_num needs one operand");
                c().i64Const(0);
            } else {
                emitNumber(op.operands[0]);
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.int_exact_ok") {
            if (op.operands.empty()) {
                fail(op, "int_exact_ok needs one operand");
                c().i32Const(0);
            } else {
                const uint32_t scratch = scratchOffset();
                emitTagged(op.operands[0]);
                c().localSet(bitsLocal_);
                c().localGet(0);
                c().localGet(bitsLocal_);
                c().i64Store(3, scratch);
                hostCall(41, static_cast<int32_t>(op.attrInt("nonneg")));
                c().localGet(0);
                c().f64Load(3, scratch);
                c().f64Const(0.0);
                c().f64Ne();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.num_ok") {
            if (op.operands.empty()) {
                fail(op, "num_ok needs one operand");
                c().i32Const(0);
            } else {
                emitTagged(op.operands[0]);
                c().localSet(bitsLocal_);
                c().localGet(bitsLocal_);
                c().i64Const(48);
                c().i64ShrU();
                c().i64Const(0xFFF8);
                c().i64And();
                c().i64Const(0x7FF8);
                c().i64Eq();
                c().i32Eqz();
                c().localGet(bitsLocal_);
                c().i64Const(static_cast<int64_t>(val::kNan));
                c().i64Eq();
                c().i32Or();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.select" || n == "xyo.select.f64") {
            if (op.operands.size() < 3) {
                fail(op, "select needs three operands");
                neutralValue(op.resultTypes.empty() ? Type::value()
                                                    : op.resultTypes[0]);
            } else {
                emitValue(op.operands[1]);
                emitValue(op.operands[2]);
                emitBool(op.operands[0]);
                c().select();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.to_str") {
            // join(x, "") は Scratch ToString と同じ exact tagged result。
            // 既存 host effect ABI を使い、WASM 側で文字列化規則を複製しない。
            if (op.operands.empty()) {
                fail(op, "to_str needs one operand");
                c().i64Const(static_cast<int64_t>(val::kEmptyStr));
            } else {
                const uint32_t scratch = scratchOffset();
                emitTagged(op.operands[0]);
                c().localSet(bitsLocal_);
                c().localGet(0);
                c().localGet(bitsLocal_);
                c().i64Store(3, scratch);
                c().localGet(0);
                c().i64Const(static_cast<int64_t>(val::kEmptyStr));
                c().i64Store(3, scratch + 8);
                hostCall(18);
                c().localGet(0);
                c().i64Load(3, scratch);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.join" || n == "xyo.letterof") {
            emitTaggedBinaryHost(op, n == "xyo.join" ? 18 : 19, 0, false);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.strlen") {
            if (op.operands.empty()) {
                fail(op, "strlen needs one operand");
                c().i64Const(0);
            } else {
                const uint32_t scratch = scratchOffset();
                emitTagged(op.operands[0]);
                c().localSet(bitsLocal_);
                c().localGet(0);
                c().localGet(bitsLocal_);
                c().i64Store(3, scratch);
                hostCall(16);
                c().localGet(0);
                c().f64Load(3, scratch);
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.timer" || n == "xyo.days2000") {
            const uint32_t scratch = scratchOffset();
            hostCall(n == "xyo.timer" ? 27 : 15);
            c().localGet(0);
            c().f64Load(3, scratch);
            canonicalBoxedFromF64();
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.matpow.try" || n == "xyo.parfor.try") {
            // これらは「最適化を適用できたか」の純粋な分岐条件。WASM 側で
            // その最適化を持たない場合は false を返し、builder が残した
            // else 側の逐次 repeat をそのまま実行すれば意味論は同じ。
            c().i32Const(0);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.strcontains") {
            emitTaggedBinaryHost(op, 20, 0, true);
            // env.h adapter は bool を f64 0/1 で返す。MLIR 側は tagged
            // Scratch boolean を期待するので exact tag へ戻す。
            c().f64Const(0.0);
            c().f64Ne();
            c().if_();
            c().i64Const(static_cast<int64_t>(val::kTrue));
            c().localSet(bitsLocal_);
            c().else_();
            c().i64Const(static_cast<int64_t>(val::kFalse));
            c().localSet(bitsLocal_);
            c().end();
            c().localGet(bitsLocal_);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.if") {
            emitIf(op);
            return;
        }
        if (n == "xyo.repeat") {
            emitRepeat(op);
            return;
        }
        if (n == "xyo.all_at_once") {
            if (op.regions.size() != 1 || !op.region(0)->entry()) {
                fail(op, "malformed xyo.all_at_once");
                return;
            }
            lowerBlock(*op.region(0)->entry());
            return;
        }
        if (n == "xyo.loop_yield") {
            // WASM では fiber yield できない。warp 属性付きだけを bounded
            // atomic loop として扱い、反復 fuel で上限を掛ける。
            if (op.attrInt("warp") == 0)
                fail(op, "non-warp loop yield cannot be represented atomically");
            return;
        }
        if (n == "xyo.warp_yield") {
            // x86 lowering では warp budget を確認して scheduler へ譲るが、
            // WASM lowering は loop fuel 4096 で bounded atomic region に
            // 限定している。上限内で完走する限り budget yield は観測不能な
            // ので、ここでは loop-carried SSA をそのまま通過させればよい。
            // 上限を超える場合は yield ではなく rollback → interpreter で
            // 正確にやり直す。
            if (op.operands.size() != op.resultTypes.size()) {
                fail(op, "warp_yield arity mismatch");
                return;
            }
            std::vector<Value> results;
            for (size_t i = 0; i < op.resultTypes.size(); ++i)
                results.push_back(op.result(static_cast<uint32_t>(i)));
            parallelCopy(op.operands, results);
            return;
        }
        if (n == "xyo.condition") {
            fail(op, "conditional loops are not implemented in native WASM yet");
            return;
        }
        fail(op, "unsupported op in native WASM lowering");
        for (size_t i = 0; i < op.resultTypes.size(); ++i) {
            neutralValue(op.resultTypes[i]);
            storeResult(op.result(static_cast<uint32_t>(i)));
        }
    }
};


bool singleBlockRegions(Block* block) {
    if (!block) return false;
    for (Op* op : block->ops) {
        for (const auto& region : op->regions) {
            if (!region || region->blocks.size() != 1 ||
                !singleBlockRegions(region->entry()))
                return false;
        }
    }
    return true;
}

void scanRegions(Block* block, Scan& scan) {
    scan.block(block);
}

} // namespace

NativeWasmLowered lowerNativeWasm(mlir::Module& source,
                                  const std::string& entryName) {
    NativeWasmLowered missing;
    mlir::Module::Function* fn = source.function(entryName);
    if (!fn || !fn->body) {
        missing.error = "missing function " + entryName;
        return missing;
    }
    if (!singleBlockRegions(fn->body)) {
        missing.error = "multi-block structured regions are not supported";
        return missing;
    }
    Scan scan;
    scanRegions(fn->body, scan);
    if (scan.slotIds.size() > 4096) {
        missing.error = "too many scalar variable slots";
        return missing;
    }
    Gen gen(source, *fn, scan.slotIds, scan.written);
    return gen.run();
}

} // namespace xyo::native
