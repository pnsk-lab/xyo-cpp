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
#include <cstdlib>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "../../core/cast.hpp"
#include "../../core/value.hpp"
#include "../../mlir/ir.hpp"
#include "../../wasm/wasm_emit.hpp"
#include "../../wasm/list_direct_abi.hpp"

namespace xyo::native {
namespace {

constexpr uint32_t kSlotBytes = 8;
int32_t maxWarpIterations() {
    static const int32_t value = [] {
        const char* env = std::getenv("XYO_NATIVE_WASM_FUEL");
        if (!env || !*env) return 100000000;
        const long long parsed = std::strtoll(env, nullptr, 10);
        if (parsed < 1) return 1;
        return parsed > INT32_MAX ? INT32_MAX : static_cast<int32_t>(parsed);
    }();
    return value;
}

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
    std::vector<std::string> listIds;
    std::unordered_map<std::string, uint32_t> listIndex;
    std::set<uint32_t> written;
    uint32_t procedureArgCount = 0;
    bool procedureReporter = false;
    bool usesDays2000 = false;
    bool usesMod = false;
    bool usesMathop = false;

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

    void list(const Op& op) {
        const std::string id(op.attrStr("id"));
        if (id.empty() || listIndex.count(id)) return;
        listIndex[id] = static_cast<uint32_t>(listIds.size());
        listIds.push_back(id);
    }

    void block(Block* b) {
        if (!b) return;
        for (Op* op : b->ops) {
            if (op->name == "xyo.getvar") variable(*op, false);
            else if (op->name == "xyo.setvar") variable(*op, true);
            // for_each writes its induction variable directly, without a
            // xyo.setvar op in the loop body.
            else if (op->name == "xyo.for_each") variable(*op, true);
            else if (op->name == "xyo.list.ptr") list(*op);
            else if (op->name == "xyo.days2000") usesDays2000 = true;
            else if (op->name == "xyo.mod" || op->name == "xyo.mod.f")
                usesMod = true;
            else if (op->name == "xyo.mathop" || op->name == "xyo.mathop.f")
                usesMathop = true;
            else if (op->name == "xyo.hostarg") {
                procedureArgCount = std::max(procedureArgCount,
                    static_cast<uint32_t>(op->attrInt("index") + 1));
            } else if (op->name == "xyo.hostret") {
                procedureReporter = true;
            }
            for (const auto& r : op->regions)
                if (r) block(r->entry());
        }
    }
};

class Gen {
public:
    struct FuncInfo {
        mlir::Module::Function* ir = nullptr;
        uint32_t wasmIndex = 0;
        bool entry = false;
        bool reporter = false;
        uint32_t argCount = 0;
    };

    Gen(mlir::Module& source, mlir::Module::Function& fn,
        std::vector<std::string> slots, const std::set<uint32_t>& written,
        std::vector<std::string> lists,
        uint32_t procedureArgs, bool procedureReporter, bool useDaysNow,
        bool useMod, bool useMathop)
        : source_(source), fn_(fn), slotIds_(std::move(slots)),
          listIds_(std::move(lists)),
          procedureArgCount_(procedureArgs),
          procedureReporter_(procedureReporter),
          useDaysNow_(useDaysNow), useMod_(useMod), useMathop_(useMathop) {
        for (uint32_t i = 0; i < slotIds_.size(); ++i)
            slotIndex_[slotIds_[i]] = i;
        for (uint32_t i = 0; i < listIds_.size(); ++i)
            listIndex_[listIds_[i]] = i;
        writableSlots_.assign(slotIds_.size(), 0);
        for (uint32_t slot : written)
            if (slot < writableSlots_.size()) writableSlots_[slot] = 2;

        const uint32_t helperType = out_.type(
            {wasm::ValType::I32, wasm::ValType::I32, wasm::ValType::I32},
            {wasm::ValType::I32});
        out_.importMemory("env", "memory", 1);
        hostHelper_ = out_.importFunc("env", "h", helperType);
        if (useDaysNow_) {
            nowHelper_ = out_.importFunc("env", "now",
                out_.type({}, {wasm::ValType::F64}));
        }
        if (useMod_) {
            modHelper_ = out_.importFunc("env", "mod",
                out_.type({wasm::ValType::F64, wasm::ValType::F64},
                          {wasm::ValType::F64}));
        }
        if (useMathop_) {
            mathopHelper_ = out_.importFunc("env", "mathop",
                out_.type({wasm::ValType::I32, wasm::ValType::F64},
                          {wasm::ValType::F64}));
        }
        // loop/recursion fuel は全関数で共有する。個別関数 local だと
        // 再帰呼出しごとに上限が復活し、atomic warp の boundedness が失われる。
        fuelGlobal_ = out_.addGlobalI32(maxWarpIterations(), true);
        statusGlobal_ = out_.addGlobalI32(0, true);

        // 先に全関数を登録する。Scratch 手続きは相互/自己再帰し得るため、
        // body の lowering 前に callee の function index が必要。
        for (auto& f : source.functions()) {
            const bool entry = f.name == fn_.name;
            const bool proc = f.op && f.op->attrInt("proc") != 0;
            if (!entry && !proc) continue;
            FuncInfo info;
            info.ir = &f;
            info.entry = entry;
            info.reporter = !entry && f.op && f.op->attrInt("ret") != 0;
            if (!entry) {
                const size_t base = info.reporter ? 2 : 1;
                if (f.argTypes.size() < base ||
                    f.argTypes.size() - base > 32) {
                    error_ = "procedure ABI arity is unsupported";
                    return;
                }
                info.argCount = static_cast<uint32_t>(f.argTypes.size() - base);
            }
            std::vector<wasm::ValType> params{wasm::ValType::I32};
            for (uint32_t i = 0; i < info.argCount; ++i)
                params.push_back(wasm::ValType::I64);
            std::vector<wasm::ValType> results;
            if (entry) results.push_back(wasm::ValType::I32);
            else if (info.reporter) results.push_back(wasm::ValType::I64);
            const uint32_t type = out_.type(params, results);
            info.wasmIndex = out_.addFunc(type);
            if (entry) {
                entryFunc_ = info.wasmIndex;
                out_.exportFunc("f", entryFunc_);
            }
            funcs_.push_back(info);
            funcIndex_[f.name] = funcs_.size() - 1;
        }
        if (!entryFunc_) error_ = "entry function was not registered";
    }

    NativeWasmLowered run() {
        NativeWasmLowered out;
        if (error_.empty()) {
            for (FuncInfo& info : funcs_) {
                emitFunction(info);
                if (!error_.empty()) break;
            }
        }
        if (!error_.empty()) {
            out.error = std::move(error_);
            return out;
        }
        out.ok = true;
        out.bytes = out_.finish();
        out.slotIds = slotIds_;
        out.listIds = listIds_;
        out.writableSlots = std::move(writableSlots_);
        out.usesStringHost = usedHost_;
        out.usesDirectListAccess = usesDirectListAccess_;
        out.procedureArgCount = procedureArgCount_;
        out.procedureReporter = procedureReporter_;
        return out;
    }

private:
    using Key = std::tuple<uint8_t, uintptr_t, uint32_t>;

    mlir::Module& source_;
    mlir::Module::Function& fn_;
    wasm::Module out_;
    wasm::Code* code_ = nullptr;
    uint32_t hostHelper_ = 0;
    uint32_t nowHelper_ = 0;
    uint32_t modHelper_ = 0;
    uint32_t mathopHelper_ = 0;
    uint32_t entryFunc_ = 0;
    uint32_t nextLocalIndex_ = 1;
    uint32_t bitsLocal_ = 0;
    uint32_t numLocal_ = 0;
    uint32_t tmpLocal_ = 0;
    uint32_t fuelGlobal_ = 0;
    uint32_t statusGlobal_ = 0;
    std::vector<FuncInfo> funcs_;
    std::unordered_map<std::string, size_t> funcIndex_;
    FuncInfo* current_ = nullptr;
    uint32_t procedureArgCount_ = 0;
    bool procedureReporter_ = false;
    bool useDaysNow_ = false;
    bool useMod_ = false;
    bool useMathop_ = false;
    std::vector<std::string> slotIds_;
    std::unordered_map<std::string, uint32_t> slotIndex_;
    std::vector<std::string> listIds_;
    std::unordered_map<std::string, uint32_t> listIndex_;
    std::vector<uint8_t> writableSlots_;
    std::map<Key, uint32_t> locals_;
    std::map<Key, wasm::ValType> localTypes_;
    std::map<const Op*, uint32_t> repeatRemaining_;
    std::vector<uint32_t> copyTempsI64_;
    std::vector<uint32_t> copyTempsF64_;
    std::vector<uint32_t> copyTempsI32_;
    std::string error_;
    bool usedHost_ = false;
    bool usesDirectListAccess_ = false;

    struct ActiveParFor {
        bool active = false;
        uint32_t iter = 0;
        uint32_t init = 0;
        double delta = 1.0;
        std::vector<uint32_t> items;
        std::vector<uint32_t> bases;
    };
    ActiveParFor parFor_;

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
        // entry の ABI だけが i32 status を返す。手続き内部では status
        // global を立てて早期 return し、caller が呼出し直後に伝播させる。
        if (!current_ || current_->entry) {
            c().i32Const(1);
        } else {
            c().i32Const(1);
            c().globalSet(statusGlobal_);
            if (current_->reporter)
                c().i64Const(static_cast<int64_t>(val::kUndefined));
        }
        c().return_();
    }

    void propagateCallBail() {
        c().globalGet(statusGlobal_);
        c().if_();
        bail();
        c().end();
    }

    void consumeFuel() {
        c().globalGet(fuelGlobal_);
        c().i32Eqz();
        c().if_();
        bail();
        c().end();
        c().globalGet(fuelGlobal_);
        c().i32Const(1);
        c().i32Sub();
        c().globalSet(fuelGlobal_);
    }

    void emitFunction(FuncInfo& info) {
        current_ = &info;
        code_ = &out_.code(info.wasmIndex);
        // ローカル index は wasm parameter 数から始まる。SSA ローカルと
        // copy temp は関数ごとに独立なので lowering state も全て破棄する。
        locals_.clear();
        localTypes_.clear();
        repeatRemaining_.clear();
        copyTempsI64_.clear();
        copyTempsF64_.clear();
        copyTempsI32_.clear();
        nextLocalIndex_ = 1 + info.argCount;
        bitsLocal_ = nextLocal(wasm::ValType::I64);
        numLocal_ = nextLocal(wasm::ValType::F64);
        tmpLocal_ = nextLocal(wasm::ValType::F64);

        if (info.entry) {
            c().i32Const(maxWarpIterations());
            c().globalSet(fuelGlobal_);
            c().i32Const(0);
            c().globalSet(statusGlobal_);
        } else {
            // 手続き entry でも 1 消費し、無限/深い直接再帰を rollback で
            // interpreter へ戻す。warp 再帰の意味論は変えず、上限超過だけを
            // transactional bailout とする。
            consumeFuel();
        }
        lowerBlock(*info.ir->body);
        if (!error_.empty()) return;
        if (info.entry) {
            c().globalGet(statusGlobal_);
        } else if (info.reporter) {
            // Scratch procedure reporters return the empty string when the
            // body ends without procedures_return (interpreter initializes
            // StackFrame::returnValue the same way).
            c().i64Const(static_cast<int64_t>(val::kEmptyStr));
        }
        c().end();
        current_ = nullptr;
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
        if (v.isBlockArg() && current_ && v.block == current_->ir->body &&
            current_->entry) {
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
        if (v.isBlockArg() && current_ && !current_->entry &&
            v.block == current_->ir->body) {
            const uint32_t base = current_->reporter ? 2 : 1;
            if (v.argIndex >= base &&
                v.argIndex - base < current_->argCount) {
                c().localGet(1 + (v.argIndex - base));
                return;
            }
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
        // Hot Scratch arithmetic is numeric. Test the NaN-boxed numeric
        // representation before the long string/bool/color cascade.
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
        c().if_();
        c().localGet(bitsLocal_);
        c().f64ReinterpretI64();
        nanToZero();
        c().localSet(numLocal_);
        c().else_();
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

    bool guaranteedNumericValue(const Value& v) const {
        if (v.type != Type::value() || !v.op) return false;
        const std::string& n = v.op->name;
        return n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
               n == "xyo.div" || n == "xyo.mod" || n == "xyo.round" ||
               n == "xyo.mathop" || n == "xyo.random" ||
               n == "xyo.timer" || n == "xyo.days2000" ||
               n == "xyo.from_num" || n == "xyo.box.f" ||
               n == "xyo.strlen" || n == "xyo.list.length" ||
               n == "xyo.list.len" || n == "xyo.list.itemnum" ||
               n == "xyo.list.itemnum.i" || n == "xyo.list.item.num" ||
               n == "xyo.list.item.num.i";
    }

    bool constF64(const Value& v, double* number) const {
        if (!v.op) return false;
        if (v.op->name == "xyo.const.f64") {
            const mlir::Attr* d = v.op->attr("d");
            if (!d) return false;
            *number = d->isDouble() ? d->d : d->isInt() ? double(d->i) : 0.0;
            return true;
        }
        uint64_t bits = 0;
        if (!constBits(v, &bits)) return false;
        const xyo::Value constant{bits};
        if (!constant.isNumber()) return false;
        *number = constant.asNumberUnchecked();
        return true;
    }

    // Leave Scratch floor-modulo as f64. left/right are already evaluated
    // exactly once in locals. Positive i32 constant divisors use the same
    // integer fast path as the x86 MLIR lowering; fractional/out-of-range
    // dividends keep the exact host implementation.
    void emitModuloLocals(uint32_t left, uint32_t right, double rightConst) {
        const int32_t divisor = static_cast<int32_t>(rightConst);
        if (!(rightConst > 0 && rightConst <= 2147483647.0 &&
              rightConst == std::floor(rightConst))) {
            c().localGet(left);
            c().localGet(right);
            c().call(modHelper_);
            return;
        }
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
        const uint32_t lhs32 = nextLocal(wasm::ValType::I32);
        const uint32_t rem = nextLocal(wasm::ValType::I32);
        c().localGet(left);
        c().localGet(left);
        c().f64Trunc();
        c().f64Eq();
        c().localGet(left);
        c().f64Const(-2147483648.0);
        c().f64Ge();
        c().i32And();
        c().localGet(left);
        c().f64Const(2147483647.0);
        c().f64Le();
        c().i32And();
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(left);
        c().i32TruncF64S();
        c().localSet(lhs32);
        c().localGet(lhs32);
        c().i32Const(divisor);
        c().i32RemS();
        c().localSet(rem);
        c().localGet(rem);
        c().i32Const(0);
        c().i32LtS();
        c().if_();
        c().localGet(rem);
        c().i32Const(divisor);
        c().i32Add();
        c().localSet(rem);
        c().end();
        c().localGet(rem);
        c().i32Eqz();
        c().if_();
        // rem==0 must preserve copysign(0, lhs), including -0.
        c().localGet(left);
        c().i64ReinterpretF64();
        c().i64Const(63);
        c().i64ShrU();
        c().i64Const(63);
        c().i64Shl();
        c().f64ReinterpretI64();
        c().localSet(result);
        c().else_();
        c().localGet(rem);
        c().f64ConvertI32S();
        c().localSet(result);
        c().end();
        c().else_();
        c().localGet(left);
        c().localGet(right);
        c().call(modHelper_);
        c().localSet(result);
        c().end();
        c().localGet(result);
    }

    // Value を Scratch ToNumber した f64 を返す。
    void emitNumber(const Value& v) {
        if (!error_.empty()) {
            c().f64Const(0.0);
            return;
        }
        if (v.type == Type::f64()) {
            // f64 SSA is already in numeric domain. Scratch's NaN→0 rule is
            // part of the tagged Value→number conversion, not something to
            // reapply to every raw arithmetic/loop-carried f64 use.
            emitValue(v);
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
        if (v.op && v.op->name == "xyo.getvar") {
            const std::string id(v.op->attrStr("id"));
            const auto slotIt = slotIndex_.find(id);
            if (slotIt != slotIndex_.end()) {
                if (const LoopVarCacheEntry* cached =
                        findLoopVarCache(slotIt->second)) {
                    c().localGet(cached->number);
                    return;
                }
            }
        }
        if (v.op && (v.op->name == "xyo.from_num" ||
                     v.op->name == "xyo.box.f") &&
            !v.op->operands.empty()) {
            // Numeric boxing round-trips through tagged bits. Keep the raw
            // f64 in a register and only preserve the box's NaN canonicalization.
            emitNumber(v.op->operands[0]);
            nanToZero();
            return;
        }
        if (guaranteedNumericValue(v)) {
            emitValue(v);
            c().f64ReinterpretI64();
            nanToZero();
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
        double rightConst = 0.0;
        const bool hasRightConst = constF64(op.operands[1], &rightConst);
        if (hasRightConst) emitModuloLocals(left, right, rightConst);
        else {
            c().localGet(left);
            c().localGet(right);
            c().call(modHelper_);
        }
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
        c().i32Const(static_cast<int32_t>(fn));
        c().localGet(input);
        c().call(mathopHelper_);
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

    // Leave Value::isNumber(bitsLocal) on the wasm stack.
    void emitIsNumberBits(uint32_t bitsLocal) {
        c().localGet(bitsLocal);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0xFFF8);
        c().i64And();
        c().i64Const(0x7FF8);
        c().i64Eq();
        c().i32Eqz();
        c().localGet(bitsLocal);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().i64Eq();
        c().i32Or();
    }

    void emitCompare(const Op& op) {
        int32_t mode = 0;
        if (op.name == "xyo.gt") mode = 1;
        else if (op.name == "xyo.eq") mode = 2;
        if (op.operands.size() < 2) {
            fail(op, "comparison needs two operands");
            c().i32Const(0);
            return;
        }
        const uint32_t leftBits = nextLocal(wasm::ValType::I64);
        const uint32_t rightBits = nextLocal(wasm::ValType::I64);
        const uint32_t leftNum = nextLocal(wasm::ValType::F64);
        const uint32_t rightNum = nextLocal(wasm::ValType::F64);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::I32);
        emitTagged(op.operands[0]);
        c().localSet(leftBits);
        emitTagged(op.operands[1]);
        c().localSet(rightBits);
        c().localGet(leftBits);
        c().f64ReinterpretI64();
        c().localSet(leftNum);
        c().localGet(rightBits);
        c().f64ReinterpretI64();
        c().localSet(rightNum);

        emitIsNumberBits(leftBits);
        emitIsNumberBits(rightBits);
        c().i32And();
        // compareLessThan fast path rejects NaN on the right, greaterThan on
        // the left, and equality on both. NaN inputs use the exact string/
        // coercion host path instead of wasm's always-false f64 comparison.
        if (mode == 0 || mode == 2) {
            c().localGet(rightNum);
            c().localGet(rightNum);
            c().f64Eq();
            c().i32And();
        }
        if (mode == 1 || mode == 2) {
            c().localGet(leftNum);
            c().localGet(leftNum);
            c().f64Eq();
            c().i32And();
        }
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(leftNum);
        c().localGet(rightNum);
        if (mode == 0) c().f64Lt();
        else if (mode == 1) c().f64Gt();
        else c().f64Eq();
        c().localSet(result);
        c().else_();
        storeScratchBits(0, leftBits);
        storeScratchBits(1, rightBits);
        hostCall(17, mode);
        loadScratchF64();
        c().f64Const(0.0);
        c().f64Ne();
        c().localSet(result);
        c().end();
        c().localGet(result);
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

    bool listBinding(const Value& ptr, uint32_t& binding) {
        if (!ptr.valid() || !ptr.op || ptr.op->name != "xyo.list.ptr")
            return false;
        const std::string id(ptr.op->attrStr("id"));
        const auto it = listIndex_.find(id);
        if (it == listIndex_.end()) return false;
        binding = it->second;
        return true;
    }

    uint32_t directListByteOffset(uint32_t binding, uint32_t word) const {
        const uint32_t base =
            (static_cast<uint32_t>(slotIds_.size()) + 3 +
             procedureArgCount_) * kSlotBytes;
        return base + binding * wasm::list_direct::kBytesPerBinding + word * 8;
    }

    // Emit contains/indexOf as a direct scan over the invocation's contiguous
    // transactional list view when the needle is known to be numeric SSA.
    // Nonzero numeric doubles have one bit representation. Zero, NaN, tagged
    // entries and non-contiguous journals use the exact host fallback.
    void emitListSearch(const Op& op, uint32_t binding, bool contains) {
        usesDirectListAccess_ = true;
        const uint32_t needleNum = nextLocal(wasm::ValType::F64);
        const uint32_t needleBits = nextLocal(wasm::ValType::I64);
        const uint32_t scanBits = nextLocal(wasm::ValType::I64);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t index = nextLocal(wasm::ValType::I32);
        const uint32_t tagged = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
#if defined(__wasm_simd128__)
        const uint32_t needleVec = nextLocal(wasm::ValType::V128);
        const uint32_t tempVec = nextLocal(wasm::ValType::V128);
#endif

        // Keep the exact tagged needle. Runtime type inspection below accepts
        // only Scratch numbers; other tagged values use the host comparator
        // without being coerced prematurely. A constant non-number needle can
        // be converted at lowering time when its Scratch numeric value is a
        // nonzero non-NaN double (the direct-scan representation domain).
        double constantNeedle = 0.0;
        bool useConstantNeedle = false;
        if (uint64_t inputBits = 0; constBits(op.operands[1], &inputBits)) {
            const xyo::Value input{inputBits};
            if (!input.isNumber()) {
                const double converted = cast::toNumberOrNaN(input);
                useConstantNeedle = !std::isnan(converted) && converted != 0.0;
                constantNeedle = converted;
            }
        }
        if (useConstantNeedle) {
            c().f64Const(constantNeedle);
            c().localSet(needleNum);
            c().localGet(needleNum);
        } else {
            emitTagged(op.operands[1]);
            c().localSet(needleBits);
            c().localGet(needleBits);
            c().f64ReinterpretI64();
            c().localSet(needleNum);
            c().localGet(needleNum);
        }
        c().i64ReinterpretF64();
        c().localSet(needleBits);

        auto hostSearch = [&] {
            storeScratchBits(0, needleBits);
            hostCall(contains ? 24 : 25, static_cast<int32_t>(binding));
            loadScratchF64();
        };

        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kFlagsWord));
        c().localSet(possible);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kLengthWord));
        c().localSet(length);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kItemsWord));
        c().localSet(dataPtr);

        // Numeric NaN and ±0 need the exact host comparator. Every other
        // numeric needle has a unique bit representation.
        c().localGet(possible);
        // Value::isNumber(): tag-space bits are non-numbers except kNan.
        c().localGet(needleBits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0xFFF8);
        c().i64And();
        c().i64Const(0x7FF8);
        c().i64Eq();
        c().i32Eqz();
        c().localGet(needleBits);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().i64Eq();
        c().i32Or();
        c().i32And();
        c().localGet(needleNum);
        c().localGet(needleNum);
        c().f64Eq();
        c().i32And();
        c().localGet(needleNum);
        c().f64Const(0.0);
        c().f64Ne();
        c().i32And();
        c().localSet(possible);
#if defined(__wasm_simd128__)
        c().localGet(needleNum);
        c().f64x2Splat();
        c().localSet(needleVec);
#endif

        c().localGet(possible);
        c().if_();
        c().f64Const(0.0);
        c().localSet(result);
        c().i32Const(0);
        c().localSet(tagged);
        c().i32Const(0);
        c().localSet(index);

#if defined(__wasm_simd128__)
        // Scan eight Values per iteration with f64x2 comparisons. Tagged
        // entries are NaN bit patterns, so eq-or-unordered is a conservative
        // "interesting lane" mask. A hit or tag leaves index at the start of
        // that eight-value chunk; the exact scalar epilogue below decides it.
        auto eqOrUnordered = [&](uint32_t byteOffset) {
            c().localGet(dataPtr);
            c().localGet(index);
            c().i32Const(3);
            c().i32Shl();
            c().i32Add();
            c().v128Load(0, byteOffset);
            c().localTee(tempVec);
            c().localGet(needleVec);
            c().f64x2Eq();
            c().localGet(tempVec);
            c().localGet(tempVec);
            c().f64x2Ne();
            c().v128Or();
        };
        c().block();
        c().loop();
        c().localGet(index);
        c().i32Const(8);
        c().i32Add();
        c().localGet(length);
        c().i32GtU();
        c().brIf(1);
        eqOrUnordered(0);
        eqOrUnordered(16);
        c().v128Or();
        eqOrUnordered(32);
        c().v128Or();
        eqOrUnordered(48);
        c().v128Or();
        c().v128AnyTrue();
        c().brIf(1);
        c().localGet(index);
        c().i32Const(8);
        c().i32Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();
#endif

        c().block();
        c().loop();
        c().localGet(index);
        c().localGet(length);
        c().i32GeU();
        c().brIf(1);

        c().localGet(dataPtr);
        c().localGet(index);
        c().i32Const(3);
        c().i32Shl();
        c().i32Add();
        c().i64Load(3, 0);
        c().localSet(scanBits);

        c().localGet(scanBits);
        c().localGet(needleBits);
        c().i64Eq();
        c().if_();
        if (contains) {
            c().f64Const(1.0);
        } else {
            c().localGet(index);
            c().f64ConvertI32U();
            c().f64Const(1.0);
            c().f64Add();
        }
        c().localSet(result);
        c().br(2);
        c().end();

        // A NaN-bitboxed non-number needs full Scratch equality (numeric
        // strings in particular). Rescan through the host rather than
        // duplicating Unicode/numeric coercion in the generated module.
        c().localGet(scanBits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0xFFF8);
        c().i64And();
        c().i64Const(0x7FF8);
        c().i64Eq();
        c().localGet(scanBits);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().i64Ne();
        c().i32And();
        c().if_();
        c().i32Const(1);
        c().localSet(tagged);
        c().br(2);
        c().end();

        c().localGet(index);
        c().i32Const(1);
        c().i32Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();

        c().localGet(tagged);
        c().if_();
        hostSearch();
        c().localSet(result);
        c().end();
        c().else_();
        hostSearch();
        c().localSet(result);
        c().end();
        c().localGet(result);
    }

    // Emit list item load with a contiguous in-transaction fast path. Only a
    // plain finite numeric in-range index is direct; special Scratch index
    // syntax, random and out-of-range cases keep the exact host path.
    void emitListItem(const Op& op, uint32_t binding) {
        usesDirectListAccess_ = true;

        const uint32_t indexNum = nextLocal(wasm::ValType::F64);
        const uint32_t indexBits = nextLocal(wasm::ValType::I64);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t offset = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t resultBits = nextLocal(wasm::ValType::I64);

        const bool rawNumericIndex = op.operands[1].type == Type::f64() ||
            op.operands[1].type == Type::i32() ||
            op.operands[1].type == Type::i64() ||
            guaranteedNumericValue(op.operands[1]);
        if (rawNumericIndex) {
            emitNumber(op.operands[1]);
            c().localSet(indexNum);
            c().localGet(indexNum);
            c().i64ReinterpretF64();
            c().localSet(indexBits);
        } else {
            emitTagged(op.operands[1]);
            c().localSet(indexBits);
            c().localGet(indexBits);
            c().f64ReinterpretI64();
            c().localSet(indexNum);
        }

        auto hostItem = [&] {
            storeScratchBits(0, indexBits);
            hostCall(23, static_cast<int32_t>(binding));
            loadScratchI64();
        };

        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kFlagsWord));
        c().localSet(possible);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kLengthWord));
        c().localSet(length);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kItemsWord));
        c().localSet(dataPtr);

        // possible &= Value::isNumber(indexBits)
        if (!rawNumericIndex) {
            c().localGet(possible);
            c().localGet(indexBits);
            c().i64Const(48);
            c().i64ShrU();
            c().i64Const(0xFFF8);
            c().i64And();
            c().i64Const(0x7FF8);
            c().i64Eq();
            c().i32Eqz();
            c().localGet(indexBits);
            c().i64Const(static_cast<int64_t>(val::kNan));
            c().i64Eq();
            c().i32Or();
            c().i32And();
        } else {
            c().localGet(possible);
        }
        // possible &= isfinite(indexNum) && 1 <= indexNum < length + 1
        c().localGet(indexNum);
        c().f64Abs();
        c().f64Const(1.7976931348623157e308);
        c().f64Le();
        c().i32And();
        c().localGet(indexNum);
        c().f64Const(1.0);
        c().f64Ge();
        c().i32And();
        c().localGet(indexNum);
        c().localGet(length);
        c().f64ConvertI32U();
        c().f64Const(1.0);
        c().f64Add();
        c().f64Lt();
        c().i32And();
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(indexNum);
        c().f64Floor();
        c().i32TruncF64U();
        c().i32Const(1);
        c().i32Sub();
        c().localSet(offset);
        c().localGet(dataPtr);
        c().localGet(offset);
        c().i32Const(3);
        c().i32Shl();
        c().i32Add();
        c().i64Load(3, 0);
        c().localSet(resultBits);
        c().else_();
        hostItem();
        c().localSet(resultBits);
        c().end();
        c().localGet(resultBits);
    }

    void storeScratchF64(unsigned index) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().localGet(numLocal_);
        c().f64Store(3, scratch);
    }

    void storeScratchBits(unsigned index, uint32_t bitsLocal) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().localGet(bitsLocal);
        c().i64Store(3, scratch);
    }

    // tagged bits をひとつ生成して scratch[index] へ書く。
    void storeScratchTagged(unsigned index, const Value& v) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        emitTagged(v);
        c().localSet(bitsLocal_);
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, scratch);
    }

    void loadScratchI64(unsigned index = 0) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().i64Load(3, scratch);
    }

    void loadScratchF64(unsigned index = 0) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().f64Load(3, scratch);
    }

    void boxCurrentF64ForResult(Type type) {
        if (type == Type::value()) canonicalBoxedFromF64();
    }

    bool emitListRead(Op& op) {
        const std::string& n = op.name;
        if (op.operands.empty()) {
            fail(op, "list op without ptr operand");
            return true;
        }
        uint32_t binding = 0;
        if (!listBinding(op.operands[0], binding)) {
            fail(op, "list operand is not a static xyo.list.ptr");
            return true;
        }
        const Type resultType = op.resultTypes.empty()
            ? Type::value() : op.resultTypes[0];

        if (n == "xyo.list.length" || n == "xyo.list.len" ||
            n == "xyo.list.len.i") {
            // queryBoundNumericList op 0 (length) は mixed-type list でも
            // 正確。入力は使わないが ABI 上 scratch[0] を 0 にしておく。
            c().f64Const(0.0);
            c().localSet(numLocal_);
            storeScratchF64(0);
            hostCall(10, static_cast<int32_t>(binding));
            loadScratchF64();
            if (resultType == Type::i32()) {
                c().i32TruncF64U();
            } else if (resultType == Type::value()) {
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return true;
        }
        if (n == "xyo.list.contents") {
            hostCall(26, static_cast<int32_t>(binding));
            loadScratchI64();
            storeResult(op.result(0));
            return true;
        }
        if (op.operands.size() < 2) {
            fail(op, "list reporter needs an index/item operand");
            neutralValue(resultType);
            storeResult(op.result(0));
            return true;
        }

        const bool item = n == "xyo.list.item" || n == "xyo.list.item.i";
        const bool numericItem = n == "xyo.list.item.num" ||
            n == "xyo.list.item.num.i";
        const bool indexOf = n == "xyo.list.itemnum" ||
            n == "xyo.list.itemnum.i";
        const bool contains = n == "xyo.list.contains";
        if (!item && !numericItem && !indexOf && !contains) return false;

        if (item || numericItem) {
            // tagged item load。index は cast::listIndex の full semantics を
            // host transaction 側で使う。random/OOB は failure ではなく
            // rollback → interpreter で同じ意味論を実行する。
            emitListItem(op, binding);
            if (numericItem) {
                c().localSet(bitsLocal_);
                emitImmediateToNumber();
                if (resultType == Type::value()) canonicalBoxedFromF64();
            }
        } else {
            // contains / item-number-of は tagged needle を入れ、f64 bool /
            // 1-based index を受け取る。連続した数値ビューでは生成コードが
            // 直接走査し、混合型だけ host の厳密比較へ落とす。
            emitListSearch(op, binding, contains);
            if (resultType == Type::boolean()) {
                c().f64Const(0.0);
                c().f64Ne();
            } else if (contains) {
                // base IR は tagged Scratch boolean を期待する。
                c().localSet(numLocal_);
                c().localGet(numLocal_);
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
            } else if (resultType == Type::value()) {
                canonicalBoxedFromF64();
            } else if (resultType == Type::i32()) {
                c().i32TruncF64S();
            }
        }
        storeResult(op.result(0));
        return true;
    }

    // Replace an element directly only when the transaction has already
    // materialized its speculative vector (kFlagSpeculative). The first
    // structural/journal write therefore still goes through the host, while
    // subsequent dense replaces avoid the import boundary. Commit scans the
    // materialized vector, so numericOnly and rollback semantics are kept.
    void emitListReplace(const Op& op, uint32_t binding) {
        usesDirectListAccess_ = true;

        const uint32_t indexNum = nextLocal(wasm::ValType::F64);
        const uint32_t indexBits = nextLocal(wasm::ValType::I64);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t offset = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t valueBits = nextLocal(wasm::ValType::I64);

        const bool rawNumericIndex = op.operands[1].type == Type::f64() ||
            op.operands[1].type == Type::i32() ||
            op.operands[1].type == Type::i64() ||
            guaranteedNumericValue(op.operands[1]);
        if (rawNumericIndex) {
            emitNumber(op.operands[1]);
            c().localSet(indexNum);
            c().localGet(indexNum);
            c().i64ReinterpretF64();
            c().localSet(indexBits);
        } else {
            emitTagged(op.operands[1]);
            c().localSet(indexBits);
            c().localGet(indexBits);
            c().f64ReinterpretI64();
            c().localSet(indexNum);
        }
        emitTagged(op.operands[2]);
        c().localSet(valueBits);

        auto hostReplace = [&] {
            storeScratchBits(0, indexBits);
            storeScratchBits(1, valueBits);
            hostCall(8, static_cast<int32_t>(binding));
        };

        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kFlagsWord));
        c().i32Const(static_cast<int32_t>(
            wasm::list_direct::kFlagContiguous |
            wasm::list_direct::kFlagSpeculative));
        c().i32And();
        c().i32Const(static_cast<int32_t>(
            wasm::list_direct::kFlagContiguous |
            wasm::list_direct::kFlagSpeculative));
        c().i32Eq();
        c().localSet(possible);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kLengthWord));
        c().localSet(length);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kItemsWord));
        c().localSet(dataPtr);

        if (!rawNumericIndex) {
            c().localGet(possible);
            c().localGet(indexBits);
            c().i64Const(48);
            c().i64ShrU();
            c().i64Const(0xFFF8);
            c().i64And();
            c().i64Const(0x7FF8);
            c().i64Eq();
            c().i32Eqz();
            c().localGet(indexBits);
            c().i64Const(static_cast<int64_t>(val::kNan));
            c().i64Eq();
            c().i32Or();
            c().i32And();
        } else {
            c().localGet(possible);
        }
        c().localGet(indexNum);
        c().f64Abs();
        c().f64Const(1.7976931348623157e308);
        c().f64Le();
        c().i32And();
        c().localGet(indexNum);
        c().f64Const(1.0);
        c().f64Ge();
        c().i32And();
        c().localGet(indexNum);
        c().localGet(length);
        c().f64ConvertI32U();
        c().f64Const(1.0);
        c().f64Add();
        c().f64Lt();
        c().i32And();
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(indexNum);
        c().f64Floor();
        c().i32TruncF64U();
        c().i32Const(1);
        c().i32Sub();
        c().localSet(offset);
        c().localGet(dataPtr);
        c().localGet(offset);
        c().i32Const(3);
        c().i32Shl();
        c().i32Add();
        c().localGet(valueBits);
        c().i64Store(3, 0);
        c().else_();
        hostReplace();
        c().end();
    }

    bool emitListWrite(Op& op) {
        const std::string& n = op.name;
        if (n != "xyo.list.add" && n != "xyo.list.replace" &&
            n != "xyo.list.replace.i" && n != "xyo.list.delete" &&
            n != "xyo.list.deleteall" && n != "xyo.list.insert")
            return false;
        if (op.operands.empty()) {
            fail(op, "list write without ptr operand");
            return true;
        }
        uint32_t binding = 0;
        if (!listBinding(op.operands[0], binding)) {
            fail(op, "list write operand is not a static xyo.list.ptr");
            return true;
        }
        int32_t helper = 13;
        bool hasIndex = false;
        bool hasValue = false;
        size_t indexOperand = 1;
        size_t valueOperand = 2;
        if (n == "xyo.list.add") {
            helper = 7;
            hasValue = true;
            valueOperand = 1;
        } else if (n == "xyo.list.replace" || n == "xyo.list.replace.i") {
            helper = 8;
            hasIndex = true;
            hasValue = true;
        } else if (n == "xyo.list.delete") {
            helper = 9;
            hasIndex = true;
        } else if (n == "xyo.list.insert") {
            helper = 14;
            hasIndex = true;
            hasValue = true;
        }
        if ((hasIndex && op.operands.size() <= indexOperand) ||
            (hasValue && op.operands.size() <= valueOperand)) {
            fail(op, "list write arity mismatch");
            return true;
        }
        if (n == "xyo.list.replace" || n == "xyo.list.replace.i") {
            emitListReplace(op, binding);
            return true;
        }
        // edit ABI: scratch[0]=tagged index / scratch[1]=tagged value。
        // append/deleteall は index 不使用だが ABI 語は 0 埋めする。
        if (hasIndex) storeScratchTagged(0, op.operands[indexOperand]);
        else {
            c().localGet(0);
            c().i64Const(0);
            c().i64Store(3, scratchOffset());
        }
        if (hasValue) storeScratchTagged(1, op.operands[valueOperand]);
        else {
            c().localGet(0);
            c().i64Const(0);
            c().i64Store(3, scratchOffset() + kSlotBytes);
        }
        hostCall(helper, static_cast<int32_t>(binding));
        return true;
    }

    bool directParamLocal(const Value& v, uint32_t& local) {
        if (!v.isBlockArg() || !current_ || current_->entry ||
            v.block != current_->ir->body)
            return false;
        const uint32_t base = current_->reporter ? 2 : 1;
        if (v.argIndex < base || v.argIndex - base >= current_->argCount)
            return false;
        local = 1 + (v.argIndex - base);
        return true;
    }

    void emitArg(Op& op) {
        const uint32_t ai = static_cast<uint32_t>(op.attrInt("index"));
        if (!current_ || current_->entry || ai >= current_->argCount) {
            fail(op, "arg index out of range");
            c().i64Const(static_cast<int64_t>(val::kUndefined));
        } else {
            c().localGet(1 + ai);
        }
        storeResult(op.result(0));
    }

    void emitProcRet(Op& op) {
        if (!current_ || current_->entry) {
            fail(op, "procret outside a procedure");
            return;
        }
        if (current_->reporter) {
            if (!op.operands.empty()) emitTagged(op.operands[0]);
            else c().i64Const(static_cast<int64_t>(val::kUndefined));
        }
        c().return_();
    }

    void emitCall(Op& op) {
        const std::string calleeName(op.attrStr("callee"));
        const auto it = funcIndex_.find(calleeName);
        if (it == funcIndex_.end()) {
            fail(op, "call to unknown function");
            return;
        }
        FuncInfo& callee = funcs_[it->second];
        // coro builder は非 warp 再帰を interpreter スタック依存で yield する
        // 必要があることを rec/defwarp で示す。atomic WASM call ではその
        // 意味論を再現できないので compile failure（warp 再帰は直接 call でよい）。
        if (op.attrInt("rec") != 0 && op.attrInt("defwarp") == 0) {
            fail(op, "non-warp recursive procedure requires scheduler yields");
            return;
        }
        if (op.operands.size() != callee.argCount) {
            fail(op, "procedure call arity mismatch");
            return;
        }
        // 実引数は左→右で確定させてから積む。host helper 呼出しや分枝を
        // 含む式でも wasm operand stack に途中値を挟まない。
        std::vector<uint32_t> temps(op.operands.size());
        for (size_t i = 0; i < op.operands.size(); ++i) {
            temps[i] = nextLocal(wasm::ValType::I64);
            emitTagged(op.operands[i]);
            c().localSet(temps[i]);
        }
        c().localGet(0);
        for (uint32_t temp : temps) c().localGet(temp);
        c().call(callee.wasmIndex);

        const bool wantsValue = !op.resultTypes.empty();
        uint32_t retTemp = 0;
        if (callee.reporter) {
            retTemp = nextLocal(wasm::ValType::I64);
            c().localSet(retTemp);
        }
        propagateCallBail();
        if (callee.reporter) {
            if (wantsValue) {
                c().localGet(retTemp);
                storeResult(op.result(0));
            }
        } else if (wantsValue) {
            c().i64Const(static_cast<int64_t>(val::kUndefined));
            storeResult(op.result(0));
        }
    }

    bool emitListOp(Op& op) {
        if (op.name == "xyo.list.ptr") {
            uint32_t binding = 0;
            if (!listBinding(op.result(0), binding)) {
                // list.ptr 自身は result を見ず attr から引く（上の通常経路は
                // result op が自分自身なのでここには来ない）。
                const std::string id(op.attrStr("id"));
                const auto it = listIndex_.find(id);
                if (it == listIndex_.end()) {
                    fail(op, "list id was not present in the pre-scan");
                    c().i64Const(0);
                } else {
                    binding = it->second;
                    c().i64Const(binding);
                }
            } else {
                c().i64Const(binding);
            }
            storeResult(op.result(0));
            return true;
        }
        if (emitListWrite(op)) return true;
        return emitListRead(op);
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
        // region として実行し、fuel を使い切ったら rollback → interpreter。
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
        const bool varCache = installLoopVarCache({body});

        c().block();
        c().loop();
        c().localGet(remaining);
        c().f64Const(0.5);
        c().f64Lt();
        c().brIf(1);

        consumeFuel();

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
        popLoopVarCache(varCache);

        // 最適化済み IR では repeat 自身が loop-carried 値を返す。
        std::vector<Value> results;
        for (size_t i = 0; i < op.resultTypes.size(); ++i)
            results.push_back(op.result(static_cast<uint32_t>(i)));
        parallelCopy(body->args, results);
    }

    void emitForEach(Op& op) {
        if (op.operands.size() != 1 || op.regions.size() != 1 ||
            !op.region(0)->entry()) {
            fail(op, "malformed xyo.for_each");
            return;
        }
        Block* body = op.region(0)->entry();
        Op* term = body->lastOp();
        if (!term || term->name != "xyo.yield" || !body->args.empty()) {
            fail(op, "for_each body must end with xyo.yield");
            return;
        }
        bool warp = false;
        for (Op* inner : body->ops)
            if (inner->name == "xyo.loop_yield" && inner->attrInt("warp") != 0)
                warp = true;
        if (!warp) {
            fail(op, "non-warp for_each requires scheduler yields");
            return;
        }
        const uint32_t count = nextLocal(wasm::ValType::F64);
        const uint32_t index = nextLocal(wasm::ValType::F64);
        emitNumber(op.operands[0]);
        c().localSet(count);
        c().f64Const(1.0);
        c().localSet(index);
        const uint32_t variable = slotFor(op);
        c().block();
        c().loop();
        // Scratch/native と同じく (index - 1) < count。
        c().localGet(index);
        c().f64Const(1.0);
        c().f64Sub();
        c().localGet(count);
        c().f64Ge();
        c().brIf(1);
        consumeFuel();
        // index は有限正整数なので raw f64 bits が exact tagged number。
        c().localGet(index);
        c().i64ReinterpretF64();
        c().localSet(bitsLocal_);
        emitRawSlotStore(variable);
        lowerBlock(*body);
        if (!error_.empty()) {
            c().end();
            c().end();
            return;
        }
        c().localGet(index);
        c().f64Const(1.0);
        c().f64Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();
    }

    void lowerNonTerminatorOps(Block& block) {
        const size_t count = block.ops.empty() ? 0 : block.ops.size() - 1;
        for (size_t i = 0; i < count; ++i) {
            if (!error_.empty()) return;
            emitOp(*block.ops[i]);
        }
    }

    struct LoopVarUses {
        std::set<std::string> reads;
        std::set<std::string> writes;
        bool opaqueCall = false;
    };

    void scanLoopVarUses(Block* block, LoopVarUses& uses) {
        if (!block) return;
        for (Op* op : block->ops) {
            if (op->name == "xyo.getvar") {
                const std::string id(op->attrStr("id"));
                if (!id.empty()) uses.reads.insert(id);
            } else if (op->name == "xyo.setvar" ||
                       op->name == "xyo.for_each") {
                const std::string id(op->attrStr("id"));
                if (!id.empty()) uses.writes.insert(id);
            } else if (op->name == "xyo.parfor.try") {
                const std::string id(op->attrStr("counter"));
                if (!id.empty()) uses.writes.insert(id);
            } else if (op->name == "xyo.call" ||
                       op->name == "xyo.matpow.try") {
                // A callee can write any scalar slot. Within one atomic wasm
                // segment nothing else can, so only explicit calls make the
                // invariant cache conservative.
                uses.opaqueCall = true;
            }
            for (const auto& region : op->regions)
                if (region) scanLoopVarUses(region->entry(), uses);
        }
    }

    struct LoopVarCacheEntry {
        uint32_t bits = 0;
        uint32_t number = 0;
    };
    struct LoopVarCacheFrame {
        std::unordered_map<uint32_t, LoopVarCacheEntry> entries;
    };
    std::vector<LoopVarCacheFrame> loopVarCaches_;

    bool installLoopVarCache(const std::vector<Block*>& blocks) {
        LoopVarUses uses;
        for (Block* block : blocks) scanLoopVarUses(block, uses);
        if (uses.opaqueCall) return false;
        LoopVarCacheFrame frame;
        for (const std::string& id : uses.reads) {
            if (uses.writes.count(id)) continue;
            auto slotIt = slotIndex_.find(id);
            if (slotIt == slotIndex_.end()) continue;
            if (frame.entries.size() >= 64) break;
            const uint32_t bits = nextLocal(wasm::ValType::I64);
            const uint32_t number = nextLocal(wasm::ValType::F64);
            emitRawSlotLoad(slotIt->second);
            c().localSet(bits);
            c().localGet(bits);
            c().localSet(bitsLocal_);
            emitImmediateToNumber();
            c().localSet(number);
            frame.entries[slotIt->second] = {bits, number};
        }
        if (frame.entries.empty()) return false;
        loopVarCaches_.push_back(std::move(frame));
        return true;
    }

    void popLoopVarCache(bool installed) {
        if (installed) loopVarCaches_.pop_back();
    }

    const LoopVarCacheEntry* findLoopVarCache(uint32_t slot) const {
        for (auto it = loopVarCaches_.rbegin(); it != loopVarCaches_.rend(); ++it) {
            const auto found = it->entries.find(slot);
            if (found != it->entries.end()) return &found->second;
        }
        return nullptr;
    }

    static std::vector<std::pair<std::string, std::string>>
    parseParForLists(const std::string& raw) {
        std::vector<std::string> tokens;
        size_t pos = 0;
        while (pos <= raw.size()) {
            const size_t sep = raw.find('\x1e', pos);
            std::string token = raw.substr(
                pos, sep == std::string::npos ? std::string::npos
                                              : sep - pos);
            if (!token.empty()) tokens.push_back(std::move(token));
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
        std::vector<std::pair<std::string, std::string>> out;
        for (size_t i = 0; i + 1 < tokens.size(); i += 2)
            out.emplace_back(tokens[i], tokens[i + 1]);
        return out;
    }

    // Execute the simple par-for append body serially, but with the same
    // indexed-write specialization as native. The transaction pre-resizes a
    // speculative vector, so generated stores remain rollback-safe.
    void emitParForTry(Op& op) {
        const uint32_t success = nextLocal(wasm::ValType::I32);
        c().i32Const(0);
        c().localSet(success);
        auto finishFalse = [&] {
            c().localGet(success);
            storeResult(op.result(0));
        };
        if (op.operands.empty() || op.regions.empty() ||
            !op.region(0)->entry() || parFor_.active) {
            if (!op.operands.empty() && !op.regions.empty() && parFor_.active)
                fail(op, "nested parfor is not supported");
            finishFalse();
            return;
        }
        const double delta = op.attr("delta") ? op.attr("delta")->asDouble(1.0)
                                              : 1.0;
        const std::vector<std::pair<std::string, std::string>> lists =
            parseParForLists(std::string(op.attrStr("lists")));
        const auto counterIt = slotIndex_.find(std::string(op.attrStr("counter")));
        if (lists.empty() || counterIt == slotIndex_.end() ||
            !std::isfinite(delta) || delta != std::floor(delta)) {
            finishFalse();
            return;
        }
        std::vector<uint32_t> bindings;
        bindings.reserve(lists.size());
        for (const auto& [id, name] : lists) {
            (void)name;
            const auto it = listIndex_.find(id);
            if (it == listIndex_.end()) {
                finishFalse();
                return;
            }
            bindings.push_back(it->second);
        }

        const uint32_t count = nextLocal(wasm::ValType::F64);
        const uint32_t safeCount = nextLocal(wasm::ValType::F64);
        const uint32_t tripF = nextLocal(wasm::ValType::F64);
        const uint32_t trip = nextLocal(wasm::ValType::I64);
        const uint32_t trip32 = nextLocal(wasm::ValType::I32);
        const uint32_t init = nextLocal(wasm::ValType::F64);
        const uint32_t usable = nextLocal(wasm::ValType::I32);
        emitNumber(op.operands[0]);
        c().localSet(count);
        // Clamp before the trapping f64→i64 conversion. Out-of-range and
        // NaN counts become trip=0, which fails the normal par-for gate and
        // uses the exact sequential fallback instead of trapping.
        c().localGet(count);
        c().f64Const(0.5);
        c().f64Ge();
        c().localGet(count);
        c().f64Const(1000000.0);
        c().f64Le();
        c().i32And();
        c().if_();
        c().localGet(count);
        c().localSet(safeCount);
        c().else_();
        c().f64Const(0.0);
        c().localSet(safeCount);
        c().end();
        c().localGet(safeCount);
        c().f64Const(0.5);
        c().f64Add();
        c().f64Floor();
        c().localSet(tripF);
        c().localGet(tripF);
        c().i64TruncF64S();
        c().localSet(trip);

        emitRawSlotLoad(counterIt->second);
        c().localSet(bitsLocal_);
        emitImmediateToNumber();
        c().localSet(init);

        // Match xyo_par_for's gates: positive moderate trip, integral
        // counter/delta and exact integer counter range. The warp-only gate
        // is structural here because this lowering only compiles warp code.
        c().localGet(count);
        c().f64Const(0.5);
        c().f64Ge();
        c().localGet(count);
        c().f64Const(1000000.0);
        c().f64Le();
        c().i32And();
        c().localGet(tripF);
        c().f64Const(512.0);
        c().f64Ge();
        c().i32And();
        c().localGet(trip);
        c().i64Const(512);
        c().i64GeS();
        c().i32And();
        c().localGet(init);
        c().localGet(init);
        c().f64Floor();
        c().f64Eq();
        c().i32And();
        c().localGet(init);
        c().f64Abs();
        c().localGet(tripF);
        c().f64Const(std::fabs(delta));
        c().f64Mul();
        c().f64Add();
        c().f64Const(9.0e15);
        c().f64Lt();
        c().i32And();
        c().localSet(usable);

        c().localGet(usable);
        c().if_();

        // Charge the whole batch once instead of paying global fuel traffic
        // in every append iteration. The same total iteration budget remains.
        c().localGet(trip);
        c().i32WrapI64();
        c().localSet(trip32);
        c().globalGet(fuelGlobal_);
        c().localGet(trip32);
        c().i32LtU();
        c().if_();
        bail();
        c().end();
        c().globalGet(fuelGlobal_);
        c().localGet(trip32);
        c().i32Sub();
        c().globalSet(fuelGlobal_);

        std::vector<uint32_t> itemLocals;
        std::vector<uint32_t> baseLocals;
        for (uint32_t binding : bindings) {
            const uint32_t items = nextLocal(wasm::ValType::I64);
            const uint32_t base = nextLocal(wasm::ValType::I64);
            const uint32_t scratch = scratchOffset();
            c().localGet(0);
            c().localGet(tripF);
            c().f64Store(3, scratch);
            hostCall(43, static_cast<int32_t>(binding));
            c().localGet(0);
            c().i64Load(3, scratch);
            c().localSet(items);
            c().localGet(0);
            c().i64Load(3, scratch + 8);
            c().localSet(base);
            itemLocals.push_back(items);
            baseLocals.push_back(base);
        }

        const uint32_t iter = nextLocal(wasm::ValType::I64);
        c().i64Const(0);
        c().localSet(iter);
        c().block();
        c().loop();
        c().localGet(iter);
        c().localGet(trip);
        c().i64GeS();
        c().brIf(1);

        ActiveParFor previous = parFor_;
        parFor_.active = true;
        parFor_.iter = iter;
        parFor_.init = init;
        parFor_.delta = delta;
        parFor_.items = itemLocals;
        parFor_.bases = baseLocals;
        lowerBlock(*op.region(0)->entry());
        parFor_ = previous;
        if (!error_.empty()) {
            c().end();
            c().end();
            c().end();
            return;
        }

        c().localGet(iter);
        c().i64Const(1);
        c().i64Add();
        c().localSet(iter);
        c().br(0);
        c().end();
        c().end();

        // Native par-for writes the final counter as init + trip * delta.
        c().localGet(init);
        c().localGet(tripF);
        c().f64Const(delta);
        c().f64Mul();
        c().f64Add();
        canonicalBoxedFromF64();
        c().localSet(bitsLocal_);
        emitRawSlotStore(counterIt->second);
        c().i32Const(1);
        c().localSet(success);
        c().end();

        c().localGet(success);
        storeResult(op.result(0));
    }

    void emitPfCtr(const Op& op) {
        if (!parFor_.active) {
            fail(op, "pfctr outside parfor body");
            c().i64Const(0);
            return;
        }
        c().localGet(parFor_.init);
        c().localGet(parFor_.iter);
        c().f64ConvertI64S();
        c().f64Const(parFor_.delta);
        c().f64Mul();
        c().f64Add();
        canonicalBoxedFromF64();
    }

    void emitPfWrite(const Op& op) {
        const int64_t slot = op.attrInt("slot", -1);
        if (!parFor_.active || slot < 0 ||
            static_cast<size_t>(slot) >= parFor_.items.size() ||
            op.operands.empty()) {
            fail(op, "bad pfwrite slot");
            return;
        }
        const uint32_t item = nextLocal(wasm::ValType::I64);
        emitTagged(op.operands[0]);
        c().localSet(item);
        c().localGet(parFor_.items[static_cast<size_t>(slot)]);
        c().localGet(parFor_.bases[static_cast<size_t>(slot)]);
        c().localGet(parFor_.iter);
        c().i64Add();
        c().i64Const(3);
        c().i64Shl();
        c().i64Add();
        c().i32WrapI64();
        c().localGet(item);
        c().i64Store(3, 0);
    }

    void emitWhile(Op& op) {
        if (op.attrInt("warp") == 0) {
            fail(op, "non-warp while requires scheduler yields");
            return;
        }
        if (op.regions.size() != 2 || !op.region(0)->entry() ||
            !op.region(1)->entry()) {
            fail(op, "malformed xyo.while");
            return;
        }
        Block* before = op.region(0)->entry();
        Block* body = op.region(1)->entry();
        Op* condTerm = before->lastOp();
        Op* bodyTerm = body->lastOp();
        if (!condTerm || condTerm->name != "xyo.condition" ||
            !bodyTerm || bodyTerm->name != "xyo.yield") {
            fail(op, "while regions must end with condition/yield");
            return;
        }
        if (before->args.size() != op.operands.size() ||
            body->args.size() + 1 != condTerm->operands.size() ||
            before->args.size() != bodyTerm->operands.size()) {
            fail(op, "while phi arity mismatch");
            return;
        }

        parallelCopy(op.operands, before->args);
        const bool varCache = installLoopVarCache({before, body});
        c().block();
        c().loop();
        lowerNonTerminatorOps(*before);
        if (!error_.empty()) {
            c().end();
            c().end();
            return;
        }
        if (condTerm->operands.empty()) {
            fail(op, "while condition is empty");
            c().end();
            c().end();
            return;
        }
        emitBool(condTerm->operands[0]);
        c().i32Eqz();
        c().brIf(1);

        // 1 回の body 実行だけを atomic に進める。fuel を超える total
        // loop/call work は rollback し、interpreter が正確にやり直す。
        consumeFuel();
        std::vector<Value> forwarded;
        for (size_t i = 1; i < condTerm->operands.size(); ++i)
            forwarded.push_back(condTerm->operands[i]);
        parallelCopy(forwarded, body->args);
        lowerNonTerminatorOps(*body);
        if (!error_.empty()) {
            c().end();
            c().end();
            return;
        }
        parallelCopy(bodyTerm->operands, before->args);
        c().br(0);
        c().end();
        c().end();
        popLoopVarCache(varCache);

        std::vector<Value> results;
        for (size_t i = 0; i < op.resultTypes.size(); ++i)
            results.push_back(op.result(static_cast<uint32_t>(i)));
        parallelCopy(before->args, results);
    }

    void lowerBlock(Block& block) {
        for (Op* op : block.ops) {
            if (!error_.empty()) return;
            if (op->name == "xyo.yield")
                continue;
            if (op->name == "func.return")
                continue;  // function epilogue below supplies the ABI result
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
            const uint32_t slot = slotFor(op);
            if (const LoopVarCacheEntry* cached = findLoopVarCache(slot))
                c().localGet(cached->bits);
            else
                emitRawSlotLoad(slot);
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
        if (n == "xyo.hostarg") {
            const uint32_t index = static_cast<uint32_t>(op.attrInt("index"));
            if (!current_ || !current_->entry || index >= procedureArgCount_) {
                fail(op, "hostarg outside the procedure entry ABI");
                c().i64Const(static_cast<int64_t>(val::kUndefined));
            } else {
                // [0,n): scalar / [n]: capture / [n+1,n+2]: helper scratch /
                // [n+3,...): procedure arguments. hot_jit が同じ layout で書く。
                const uint32_t offset =
                    (static_cast<uint32_t>(slotIds_.size()) + 3 + index) *
                    kSlotBytes;
                c().localGet(0);
                c().i64Load(3, offset);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.hostret") {
            if (!current_ || !current_->entry || op.operands.empty()) {
                fail(op, "hostret outside the procedure entry ABI");
                return;
            }
            emitTagged(op.operands[0]);
            c().localSet(bitsLocal_);
            // capture slot slots[n] は repeat count と同じ host ABI 語を使う。
            emitRawSlotStore(static_cast<uint32_t>(slotIds_.size()));
            return;
        }
        if (n == "xyo.arg") {
            emitArg(op);
            return;
        }
        if (n == "xyo.procret") {
            emitProcRet(op);
            return;
        }
        if (n == "xyo.call") {
            emitCall(op);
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
                double rightConst = 0.0;
                const bool hasRightConst = constF64(op.operands[1], &rightConst);
                if (hasRightConst) emitModuloLocals(left, right, rightConst);
                else {
                    c().localGet(left);
                    c().localGet(right);
                    c().call(modHelper_);
                }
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
            if (n == "xyo.days2000") {
                c().call(nowHelper_);
            } else {
                hostCall(27);
                c().localGet(0);
                c().f64Load(3, scratch);
            }
            canonicalBoxedFromF64();
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.parfor.try") {
            emitParForTry(op);
            return;
        }
        if (n == "xyo.matpow.try") {
            // これは「最適化を適用できたか」の純粋な分岐条件。WASM 側で
            // その最適化を持たない場合は false を返し、builder が残した
            // else 側の逐次ループをそのまま実行すれば意味論は同じ。
            c().i32Const(0);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.pfctr") {
            emitPfCtr(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.pfwrite") {
            emitPfWrite(op);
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
        if (n.rfind("xyo.list.", 0) == 0) {
            emitListOp(op);
            return;
        }
        if (n == "xyo.if") {
            emitIf(op);
            return;
        }
        if (n == "xyo.empty_repeat") {
            if (op.operands.empty()) {
                fail(op, "empty_repeat needs a count");
                return;
            }
            const uint32_t remaining = nextLocal(wasm::ValType::F64);
            emitNumber(op.operands[0]);
            c().localSet(remaining);
            c().block();
            c().loop();
            c().localGet(remaining);
            c().f64Const(0.5);
            c().f64Lt();
            c().brIf(1);
            // empty_repeat has no Scratch state effects. Mirror the native
            // helper's quantum jumping instead of counting every empty tick:
            // termination and NaN/Infinity behavior are unchanged, while the
            // normal finite case skips qmaxPure-sized chunks.
            c().localGet(remaining);
            c().f64Const(16384.0);
            c().f64Sub();
            c().localSet(remaining);
            c().br(0);
            c().end();
            c().end();
            return;
        }
        if (n == "xyo.repeat") {
            emitRepeat(op);
            return;
        }
        if (n == "xyo.while") {
            emitWhile(op);
            return;
        }
        if (n == "xyo.for_each") {
            emitForEach(op);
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
            // WASM lowering は loop fuel で bounded atomic region に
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
    for (const auto& f : source.functions()) {
        const bool use = f.name == entryName ||
            (f.op && f.op->attrInt("proc") != 0);
        if (!use) continue;
        if (!singleBlockRegions(f.body)) {
            missing.error = "multi-block structured regions are not supported";
            return missing;
        }
    }
    Scan scan;
    for (const auto& f : source.functions()) {
        const bool use = f.name == entryName ||
            (f.op && f.op->attrInt("proc") != 0);
        if (use) scanRegions(f.body, scan);
    }
    if (scan.slotIds.size() > 4096) {
        missing.error = "too many scalar variable slots";
        return missing;
    }
    Gen gen(source, *fn, scan.slotIds, scan.written, scan.listIds,
            scan.procedureArgCount, scan.procedureReporter,
            scan.usesDays2000, scan.usesMod, scan.usesMathop);
    return gen.run();
}

} // namespace xyo::native
