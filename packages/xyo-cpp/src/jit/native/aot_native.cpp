// xyo-cpp: native AOT — 生成コードが callSym で埋め込むホストアドレスを
// AOT オブジェクトのシンボル名へ逆引きする双方向テーブル。
// kRtSymbols（rt_symbols.cpp）+ ネイティブ固有補助
// （canonical_number/intExactOk/puts）をカバーする。
// あわせて compileProjectAot（全スクリプトの lowering + オブジェクト
// 直列化）と NativeAotObject（パース + relocation + シンボル解決）を実装。
#include "aot_native.hpp"

#include "lower_native_internal.hpp"
#include "lower_native.hpp"

#include <cstdio>
#include <cstring>
#include <utility>

#include "../../engine/runtime.hpp"
#include "../../model/target.hpp"
#include "../../mlir/scratch_build.hpp"
#include "../../mlir/frontend.hpp"
#include "../../core/gc.hpp"

extern "C" int puts(const char*);

namespace xyo::native {
namespace {

// kRtSymbols に載らないネイティブ lowering 固有の helper。
// 名前は AOT オブジェクトの未定義シンボルとして記録されるため、
// aotHelperName/aotHelperAddr の両方向で同じ文字列を使う。
const std::pair<const char*, const void*> kAuxHelpers[] = {
    {"xyo_native_canonical_number",
     reinterpret_cast<const void*>(&::xyo_native_canonical_number)},
    {"xyo_native_intExactOk",
     reinterpret_cast<const void*>(&xyo::native_detail::intExactOk)},
    {"puts", reinterpret_cast<const void*>(&::puts)},
};

} // namespace

const char* aotHelperName(const void* addr) {
    for (auto it = xyo::rtSymbolsBegin(); it != xyo::rtSymbolsEnd(); ++it)
        if (it->second == addr) return it->first;
    for (const auto& [name, a] : kAuxHelpers)
        if (a == addr) return name;
    return nullptr;
}

void* aotHelperAddr(const char* name) {
    if (!name) return nullptr;
    for (auto it = xyo::rtSymbolsBegin(); it != xyo::rtSymbolsEnd(); ++it)
        if (std::strcmp(it->first, name) == 0) return it->second;
    for (const auto& [n, a] : kAuxHelpers)
        if (std::strcmp(n, name) == 0)
            return const_cast<void*>(a);
    return nullptr;
}

namespace {

// ---- meta JSON helpers（src/aot/aot.cpp の buildMeta と同じ v2 形式） ----

void appendEscaped(std::string& s, std::string_view v) {
    static const char* hex = "0123456789abcdef";
    for (unsigned char c : v) {
        switch (c) {
        case '"': s += "\\\""; break;
        case '\\': s += "\\\\"; break;
        case '\n': s += "\\n"; break;
        case '\r': s += "\\r"; break;
        case '\t': s += "\\t"; break;
        default:
            if (c < 0x20) {
                s += "\\u00";
                s.push_back(hex[c >> 4]);
                s.push_back(hex[c & 15]);
            } else {
                s.push_back(char(c));
            }
        }
    }
}

std::string hexOf(const std::string& raw) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(hex[c >> 4]);
        out.push_back(hex[c & 15]);
    }
    return out;
}

// 1 スクリプト分の meta レコード（compileProjectAot のループが満たす）。
struct NativeScriptMeta {
    std::string top;    // script top block id
    int ti = 0;         // Runtime::targets 順 index
    std::string entry;  // "xyo_aot_script_N"
    bool mayYield = true;
    bool mainThread = true;
    std::map<std::string, std::string> procs;  // vkey -> fnName(=sym)
};

std::string buildMetaNative(uint64_t hash,
                            const std::vector<NativeScriptMeta>& scripts,
                            const AotBuild& build) {
    std::string s;
    s.reserve(256 + scripts.size() * 128 + build.slots.size() * 48);
    s += "{\"v\":2,\"hash\":\"";
    char hb[32];
    std::snprintf(hb, sizeof(hb), "%016llx",
                  (unsigned long long)hash);
    s += hb;
    s += "\",\"scripts\":[";
    bool first = true;
    for (const NativeScriptMeta& m : scripts) {
        if (!first) s += ',';
        first = false;
        s += "{\"top\":\"";
        appendEscaped(s, m.top);
        s += "\",\"ti\":";
        s += std::to_string(m.ti);
        s += ",\"entry\":\"";
        appendEscaped(s, m.entry);
        s += "\",\"mayYield\":";
        s += m.mayYield ? "true" : "false";
        s += ",\"mainThread\":";
        s += m.mainThread ? "true" : "false";
        s += ",\"procs\":[";
        bool fp = true;
        for (const auto& [vk, sym] : m.procs) {
            if (!fp) s += ',';
            fp = false;
            s += "[\"";
            appendEscaped(s, vk);
            s += "\",\"";
            appendEscaped(s, sym);
            s += "\"]";
        }
        s += "]}";
    }
    s += "],\"slots\":[";
    bool fs = true;
    for (size_t i = 0; i < build.slots.size(); ++i) {
        const AotSlotRec& sl = build.slots[i];
        if (!fs) s += ',';
        fs = false;
        s += "{\"k\":";
        s += std::to_string(static_cast<int>(sl.kind));
        s += ",\"i\":";
        s += std::to_string(i);
        if (sl.kind == 3 /*StrLit*/) {
            s += ",\"h\":\"";
            s += hexOf(sl.key);
            s += '"';
        } else {
            s += ",\"s\":\"";
            appendEscaped(s, sl.key);
            s += '"';
        }
        s += '}';
    }
    s += "]}";
    return s;
}

// リトルエンディアン書き込みヘルパ（オブジェクト直列化用）。
void putU32(std::vector<uint8_t>& o, uint32_t v) {
    o.push_back(uint8_t(v));
    o.push_back(uint8_t(v >> 8));
    o.push_back(uint8_t(v >> 16));
    o.push_back(uint8_t(v >> 24));
}
void putU64(std::vector<uint8_t>& o, uint64_t v) {
    for (int i = 0; i < 8; ++i) o.push_back(uint8_t(v >> (8 * i)));
}
uint32_t getU32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint64_t getU64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t(p[i]) << (8 * i);
    return v;
}

} // namespace

bool compileProjectAot(Runtime& rt, uint64_t projectHash,
                       aot::BuildResult& out, std::string* why,
                       const aot::ProgressCallback& progress) {
    AotBuild build;
    std::vector<AotScriptOut> scriptOuts;
    std::vector<NativeScriptMeta> metas;

    // 文字列リテラルの SStr* は StrLit slot へ内容コピーするが、
    // emitConstBits が view() を読む間は生存が必要。コンパイル期間だけ
    // GC ルートへ登録する（backend_native::compile と同じ契約）。
    std::vector<SStr*> keepAlive;
    void* rootKey = &keepAlive;
    Gc::get().addRootProvider(rootKey, [&keepAlive](Gc& g) {
        for (SStr* s : keepAlive) g.markPtr(s);
    });

    size_t totalScripts = 0;
    for (Target* t : rt.targets)
        if (t && t->blocks && t->isOriginal)
            totalScripts += t->blocks->getScripts().size();
    aot::reportProgress(progress, aot::ProgressStage::Codegen, 0,
                        totalScripts);
    size_t visited = 0;
    int n = 0;
    int ti = -1;
    for (Target* t : rt.targets) {
        ++ti;
        if (!t || !t->blocks || !t->isOriginal) continue;
        for (const std::string& sid : t->blocks->getScripts()) {
            aot::reportProgress(progress, aot::ProgressStage::Codegen,
                                ++visited, totalScripts);
            const Block* top = t->blocks->getBlock(sid);
            if (!top) continue;
            const std::string entry =
                "xyo_aot_script_" + std::to_string(n);

            mlir::Module m;
            m.singleSpawn = top->opcode == "event_whenflagclicked";
            mlir::computeIntEligibilityForBackend(rt, t, t->blocks, m);
            mlir::BuildOptions buildOpts;
            buildOpts.coroMode = true;
            buildOpts.target = t;
            const mlir::StringPinner pin =
                [&keepAlive](const xyo::Value& lit) -> uint64_t {
                    if (lit.isString()) {
                        SStr* s = lit.asStrPtr();
                        if (s) keepAlive.push_back(s);
                    }
                    return lit.bits;
                };
            std::map<std::string, std::string> procNames;
            const mlir::BuildOutcome built = mlir::buildScriptFromBlocks(
                m, *t->blocks, sid, entry, pin, &procNames, &buildOpts);
            if (!built.ok) continue;
            mlir::computeNumericTypesForBackend(rt, t, t->blocks, m);
            std::vector<mlir::Diagnostic> errors;
            if (!mlir::verify(m, &errors)) continue;
            mlir::PassStats stats;
            mlir::runStandardPipeline(m, &stats);
            if (!mlir::verify(m, &errors)) continue;
            for (SStr* s : m.pinnedStrings) keepAlive.push_back(s);

            // AOT モード: ExecMem は使わず生コード + relocation を得る。
            ExecMem scratch;
            AotScriptOut aotOut;
            NativeLowered lowered = lowerNative(
                m, entry, scratch, &build, &aotOut, uint32_t(ti));
            if (!lowered.ok) continue;

            // mainThread: 生成コードが呼ぶ helper が xyo_rt_* または
            // clone 生成/削除なら mainThread 固定（lower_llvm.cpp と同規則）。
            bool mainThread = false;
            for (const AotReloc& r : aotOut.relocs) {
                if (r.sym >= build.syms.size()) continue;
                const AotBuild::Sym& s = build.syms[r.sym];
                if (s.kind != AotSymKind::Helper) continue;
                const std::string& nm = s.name;
                if (nm.rfind("xyo_rt_", 0) == 0 ||
                    nm == "xyo_ctl_createclone" ||
                    nm == "xyo_ctl_deleteclone" ||
                    nm == "xyo_ctl_deleteclone_begin") {
                    mainThread = true;
                    break;
                }
            }

            NativeScriptMeta meta;
            meta.top = sid;
            meta.ti = ti;
            meta.entry = entry;
            meta.mayYield = lowered.mayYield;
            meta.mainThread = mainThread;
            meta.procs = std::move(procNames);
            metas.push_back(std::move(meta));
            scriptOuts.push_back(std::move(aotOut));
            ++n;
        }
    }
    Gc::get().removeRootProvider(rootKey);

    if (metas.empty()) {
        if (why) *why = "no compilable scripts";
        return false;
    }

    // ---- code セクションのレイアウト確定 + Code シンボル採番 ----
    std::vector<uint64_t> codeBase(metas.size(), 0);
    uint64_t codeLen = 0;
    for (size_t i = 0; i < metas.size(); ++i) {
        codeBase[i] = codeLen;
        codeLen += scriptOuts[i].code.size();
    }
    // 各関数（entry + proc）を Code シンボルとして登録。値は code
    // セクション先頭からの絶対オフセット。
    for (size_t i = 0; i < metas.size(); ++i) {
        for (const auto& [fn, off] : scriptOuts[i].fnOffsets) {
            build.internSym(fn, AotSymKind::Code, codeBase[i] + off);
        }
    }
    // メタ JSON とスロット配列ベースのシンボル。
    build.internSym("xyo_aot_meta", AotSymKind::Meta, 0);
    build.internSym("xyo_aot_slots", AotSymKind::Slot, 0);

    // ---- data セクションのレイアウト確定 ----
    std::vector<uint64_t> blobOff(build.dataBlobs.size(), 0);
    uint64_t dataLen = 0;
    for (size_t i = 0; i < build.dataBlobs.size(); ++i) {
        blobOff[i] = dataLen;
        dataLen += build.dataBlobs[i].bytes.size();
    }

    // ---- relocation（code オフセットをセクション絶対へ） ----
    struct OutReloc {
        uint32_t codeOff;
        uint32_t sym;
        int64_t addend;
    };
    std::vector<OutReloc> relocs;
    for (size_t i = 0; i < metas.size(); ++i)
        for (const AotReloc& r : scriptOuts[i].relocs)
            relocs.push_back(
                {uint32_t(codeBase[i] + r.codeOff), r.sym, r.addend});

    // ---- 各セクションをバイト列へ ----
    const std::string metaJson = buildMetaNative(projectHash, metas, build);
    std::vector<uint8_t> metaBytes(metaJson.begin(), metaJson.end());
    metaBytes.push_back(0);  // NUL 終端（lookupSymbol は char* として返す）

    std::vector<uint8_t> symtab;
    for (const AotBuild::Sym& s : build.syms) {
        uint64_t val = s.value;
        if (s.kind == AotSymKind::Data && val < blobOff.size())
            val = blobOff[val];  // data blob index -> セクション内オフセット
        putU32(symtab, uint32_t(s.name.size()));
        symtab.push_back(uint8_t(s.kind));
        symtab.push_back(0);
        symtab.push_back(0);
        symtab.push_back(0);
        symtab.insert(symtab.end(), s.name.begin(), s.name.end());
        putU64(symtab, val);
    }

    std::vector<uint8_t> relocBytes;
    for (const OutReloc& r : relocs) {
        putU32(relocBytes, r.codeOff);
        putU32(relocBytes, r.sym);
        putU64(relocBytes, uint64_t(r.addend));
    }

    std::vector<uint8_t> codeBytes;
    codeBytes.reserve(size_t(codeLen));
    for (const AotScriptOut& so : scriptOuts)
        codeBytes.insert(codeBytes.end(), so.code.begin(), so.code.end());

    std::vector<uint8_t> dataBytes;
    dataBytes.reserve(size_t(dataLen));
    for (const AotBuild::DataBlob& b : build.dataBlobs)
        dataBytes.insert(dataBytes.end(), b.bytes.begin(), b.bytes.end());

    // ---- オブジェクト組立 ----
    const uint64_t metaOff = kAotHeaderSize;
    const uint64_t symOff = metaOff + metaBytes.size();
    const uint64_t relocOff = symOff + symtab.size();
    const uint64_t codeOff = relocOff + relocBytes.size();
    const uint64_t dataOff = codeOff + codeBytes.size();
    const uint64_t total = dataOff + dataBytes.size();

    std::vector<uint8_t> obj;
    obj.reserve(size_t(total));
    // header (120 bytes)
    putU64(obj, kAotMagic);
    putU32(obj, kAotVersion);
    putU32(obj, uint32_t(kAotHeaderSize));
    putU32(obj, uint32_t(metas.size()));   // numScripts
    putU32(obj, uint32_t(build.syms.size()));  // numSyms
    putU32(obj, uint32_t(relocs.size()));  // numRelocs
    putU32(obj, uint32_t(build.dataBlobs.size()));  // numDataBlobs
    putU32(obj, uint32_t(build.slots.size()));      // numSlots
    putU32(obj, 0);                          // reserved
    putU64(obj, metaOff);  putU64(obj, metaBytes.size());
    putU64(obj, symOff);   putU64(obj, symtab.size());
    putU64(obj, relocOff); putU64(obj, relocBytes.size());
    putU64(obj, codeOff);  putU64(obj, codeBytes.size());
    putU64(obj, dataOff);  putU64(obj, dataBytes.size());
    // sections
    obj.insert(obj.end(), metaBytes.begin(), metaBytes.end());
    obj.insert(obj.end(), symtab.begin(), symtab.end());
    obj.insert(obj.end(), relocBytes.begin(), relocBytes.end());
    obj.insert(obj.end(), codeBytes.begin(), codeBytes.end());
    obj.insert(obj.end(), dataBytes.begin(), dataBytes.end());

    aot::reportProgress(progress, aot::ProgressStage::EmitObject);
    out.object.assign(reinterpret_cast<const char*>(obj.data()), obj.size());
    out.meta = metaJson;
    out.scripts = n;
    out.slots = int(build.slots.size());
    aot::reportProgress(progress, aot::ProgressStage::Compiled);
    return true;
}

// ================= NativeAotObject =================

void* NativeAotObject::resolve(const Sym& s) {
    switch (s.kind) {
    case AotSymKind::Code:  return codeBase_ + s.value;
    case AotSymKind::Data:  return dataBase_ + s.value;
    case AotSymKind::Meta:  return metaBase_ + s.value;
    case AotSymKind::Helper: return aotHelperAddr(s.name.c_str());
    case AotSymKind::Slot:
        return s.value < slotCells_.size() ? &slotCells_[s.value] : nullptr;
    }
    return nullptr;
}

void* NativeAotObject::lookup(const std::string& name) {
    auto it = symByName_.find(name);
    if (it == symByName_.end()) return nullptr;
    return resolve(syms_[it->second]);
}

bool NativeAotObject::load(const void* object, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(object);
    if (!p || size < kAotHeaderSize) return false;
    if (getU64(p) != kAotMagic) return false;
    if (getU32(p + 8) != kAotVersion) return false;
    if (getU32(p + 12) != uint32_t(kAotHeaderSize)) return false;

    const uint32_t numSyms = getU32(p + 20);
    const uint32_t numRelocs = getU32(p + 24);
    const uint32_t numSlots = getU32(p + 32);
    const uint64_t metaOff = getU64(p + 40),  metaLen = getU64(p + 48);
    const uint64_t symOff = getU64(p + 56),   symLen = getU64(p + 64);
    const uint64_t relocOff = getU64(p + 72), relocLen = getU64(p + 80);
    const uint64_t codeOff = getU64(p + 88),  codeLen = getU64(p + 96);
    const uint64_t dataOff = getU64(p + 104), dataLen = getU64(p + 112);

    // 範囲検査
    auto inRange = [&](uint64_t off, uint64_t len) {
        return off <= size && len <= size - off;
    };
    if (!inRange(metaOff, metaLen) || !inRange(symOff, symLen) ||
        !inRange(relocOff, relocLen) || !inRange(codeOff, codeLen) ||
        !inRange(dataOff, dataLen))
        return false;

    slotCells_.assign(numSlots, nullptr);

    // code+data+meta を 1 領域へ（reloc patch は finalize 前の RW 窓で）。
    const uint64_t total = codeLen + dataLen + metaLen;
    uint8_t* base = mem_.alloc(size_t(total));
    if (!base) return false;
    codeBase_ = base;
    dataBase_ = base + codeLen;
    metaBase_ = base + codeLen + dataLen;
    codeLen_ = codeLen;
    dataLen_ = dataLen;
    metaLen_ = metaLen;
    std::memcpy(codeBase_, p + codeOff, size_t(codeLen));
    std::memcpy(dataBase_, p + dataOff, size_t(dataLen));
    std::memcpy(metaBase_, p + metaOff, size_t(metaLen));

    // symtab パース
    syms_.clear();
    symByName_.clear();
    {
        const uint8_t* sp = p + symOff;
        const uint8_t* send = sp + symLen;
        for (uint32_t i = 0; i < numSyms && sp < send; ++i) {
            if (send - sp < 9) return false;
            const uint32_t nameLen = getU32(sp);
            const uint8_t kind = sp[4];
            sp += 8;  // nameLen(4) + kind(1) + pad(3)
            if (nameLen > uint64_t(send - sp)) return false;
            Sym s;
            s.name.assign(reinterpret_cast<const char*>(sp), nameLen);
            s.kind = static_cast<AotSymKind>(kind);
            sp += nameLen;
            if (send - sp < 8) return false;
            s.value = getU64(sp);
            sp += 8;
            symByName_[s.name] = uint32_t(syms_.size());
            syms_.push_back(std::move(s));
        }
    }

    // reloc 適用: imm64 フィールドへ symValue+addend を書き込む。
    {
        const uint8_t* rp = p + relocOff;
        const uint8_t* rend = rp + relocLen;
        for (uint32_t i = 0; i < numRelocs && rp < rend; ++i) {
            if (rend - rp < 16) return false;
            const uint32_t codeOff = getU32(rp);
            const uint32_t symIdx = getU32(rp + 4);
            const int64_t addend = int64_t(getU64(rp + 8));
            rp += 16;
            if (symIdx >= syms_.size()) return false;
            if (uint64_t(codeOff) + 8 > codeLen_) return false;
            void* resolved = resolve(syms_[symIdx]);
            if (!resolved) return false;
            const uint64_t val =
                uint64_t(reinterpret_cast<uintptr_t>(resolved)) +
                uint64_t(addend);
            std::memcpy(codeBase_ + codeOff, &val, 8);
        }
    }

    mem_.finalize();
    return true;
}

} // namespace xyo::native
