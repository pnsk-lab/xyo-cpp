// xyo-cpp: native (LLVM-free x86-64) backend AOT.
//
// compileProjectAot lowers every script to raw machine code via
// native::lowerNative in AOT mode and serializes a self-contained
// "XYONAT01" object (custom container, not ELF/COFF). NativeAotObject
// parses that object back, allocates executable memory, applies
// relocations and resolves symbols for JitEngine::loadAot.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "aot_emit.hpp"
#include "exec_mem.hpp"
#include "../../aot/aot.hpp"

namespace xyo {
struct Runtime;
} // namespace xyo

namespace xyo::native {

/// 全スクリプトを native lowering で AOT オブジェクト化する。
/// 失敗時は false（why に理由）。成功時 out.object/meta/scripts/slots を満たす。
bool compileProjectAot(Runtime& rt, uint64_t projectHash,
                       aot::BuildResult& out, std::string* why,
                       const aot::ProgressCallback& progress = {});

/// パース済み AOT オブジェクト。addObjectFile が生成し、lookupSymbol が
/// シンボル名→実行時アドレスを返す。生成コード・データ・メタは 1 つの
/// ExecMem 領域に置かれ、finalize 後は読み取り専用。
class NativeAotObject {
public:
    NativeAotObject() = default;
    NativeAotObject(NativeAotObject&&) = default;
    NativeAotObject& operator=(NativeAotObject&&) = default;
    NativeAotObject(const NativeAotObject&) = delete;
    NativeAotObject& operator=(const NativeAotObject&) = delete;

    /// オブジェクトバイト列をパースし、コード/データ/メタを ExecMem へ
    /// コピー、relocation を適用して finalize する。失敗時 false。
    bool load(const void* object, size_t size);

    /// シンボル名 → 実行時アドレス。未知なら nullptr。
    void* lookup(const std::string& name);

    /// ランタイムスロットセル数（loadAot の packed slots 用）。
    size_t slotCount() const { return slotCells_.size(); }

private:
    struct Sym {
        std::string name;
        AotSymKind kind = AotSymKind::Code;
        uint64_t value = 0;
    };

    ExecMem mem_;
    uint8_t* codeBase_ = nullptr;
    uint8_t* dataBase_ = nullptr;
    uint8_t* metaBase_ = nullptr;
    uint64_t codeLen_ = 0;
    uint64_t dataLen_ = 0;
    uint64_t metaLen_ = 0;
    std::vector<Sym> syms_;
    std::unordered_map<std::string, uint32_t> symByName_;
    // v2 packed slots: lookupSymbol("xyo_aot_slot_N") → &slotCells_[N]、
    // lookupSymbol("xyo_aot_slots") → slotCells_.data()。
    std::vector<void*> slotCells_;

    void* resolve(const Sym& s);
};

} // namespace xyo::native
