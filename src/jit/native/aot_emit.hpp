// xyo-cpp: native (LLVM-free x86-64) backend AOT support.
//
// The native lowering embeds host pointers directly into machine code
// (helper call targets, variable id/name strings, BlockCached*, string
// literals, constant blobs, &xyo_list_limit). A JIT runs in the same
// process so those absolute addresses are valid; an AOT object loaded by a
// different process needs every one of them turned into a relocation.
//
// This header defines the per-object build state shared by lowerNative
// (emit side) and the object serializer/parser (load side). The on-disk
// format is a small custom container — not ELF/COFF — because the native
// backend emits raw machine code with its own relocation records.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace xyo::native {

// ---- symbol kinds (object symbol table) ----
enum class AotSymKind : uint8_t {
    Code = 0,    // value = offset into code section
    Data = 1,    // value = offset into data section
    Meta = 2,    // value unused; resolves to the meta JSON string
    Helper = 3,  // value unused; resolved by name via rt symbol lookup
    Slot = 4,    // value = index into the runtime slot-cell array
};

// ---- relocation kinds ----
enum class AotRelocKind : uint8_t {
    Imm64 = 0,   // patch the imm64 field at codeOff with symValue+addend
};

// One relocation record. `sym` indexes the object symbol table.
struct AotReloc {
    uint32_t codeOff = 0;   // offset of the imm64 field within the script blob
    uint32_t sym = 0;       // symbol table index
    int64_t addend = 0;
};

// A runtime slot the generated code references through xyo_aot_slot_N.
// kind mirrors xyo::AotSlotKind (BlockCached=2, StrLit=3, ...).
struct AotSlotRec {
    uint8_t kind = 0;
    std::string key;        // BlockCached: "ti\x01blockId"; StrLit: UTF-16 bytes
};

// Per-script output produced by lowerNative in AOT mode.
struct AotScriptOut {
    std::vector<uint8_t> code;
    uint32_t entryOff = 0;
    bool mayYield = false;
    bool voluntaryYield = false;
    bool mainThread = false;
    std::vector<AotReloc> relocs;
    // function name -> offset within `code` (entry + proc functions).
    std::vector<std::pair<std::string, uint32_t>> fnOffsets;
    // slot indices (into the global slot table) used by this script —
    // emitted into meta only via the global slot list; kept for clarity.
};

// Global per-object build state. Owned by the AOT compile driver and
// shared by every lowerNative call so strings/slots/helpers dedup across
// scripts. Indices stored in relocs/scripts refer into these tables.
struct AotBuild {
    // ---- data blobs (id/name/cstr/const words) ----
    struct DataBlob {
        std::vector<uint8_t> bytes;
    };
    std::vector<DataBlob> dataBlobs;
    // dedup key: type byte + raw bytes
    std::unordered_map<std::string, uint32_t> dataIndex;

    // ---- runtime slots (BlockCached / StrLit) ----
    std::vector<AotSlotRec> slots;
    std::unordered_map<std::string, uint32_t> slotIndex; // kind+key -> index

    // ---- object symbol table (name -> kind+value) ----
    // Helper call targets are stored here too (kind=Helper, name=helper
    // symbol name) so relocations and lookupSymbol share one table.
    struct Sym {
        std::string name;
        AotSymKind kind = AotSymKind::Code;
        uint64_t value = 0;
    };
    std::vector<Sym> syms;
    std::unordered_map<std::string, uint32_t> symIndex;

    // Intern a byte blob; returns data-blob index. `type` namespaces the
    // dedup key (0=utf8 cstr, 1=utf16 name, 2=const words, 3=raw).
    uint32_t internData(uint8_t type, const void* bytes, size_t n);
    // Intern a runtime slot; returns slot index.
    uint32_t internSlot(uint8_t kind, const std::string& key);
    // Intern an object symbol; returns symbol-table index. `kind`/`value`
    // are filled by the driver once section offsets are known — for now we
    // record the name and let the driver set kind/value before serialize.
    uint32_t internSym(const std::string& name, AotSymKind kind, uint64_t value);
};

// Object file magic: "XYONAT01" little-endian.
inline constexpr uint64_t kAotMagic = 0x313054414e4f5958ull; // "XYONAT01" LE
inline constexpr uint32_t kAotVersion = 1;
// Header layout (all little-endian, fixed size, naturally aligned):
//   u64 magic
//   u32 version, u32 headerSize, u32 numScripts, u32 numSyms,
//       u32 numRelocs, u32 numDataBlobs, u32 numSlots, u32 reserved
//   u64 metaOff, u64 metaLen, u64 symOff, u64 symLen,
//       u64 relocOff, u64 relocLen, u64 codeOff, u64 codeLen,
//       u64 dataOff, u64 dataLen
// Sections (offsets are absolute from object start):
//   meta   = JSON metadata (NUL-terminated)
//   symtab = numSyms records: {u32 nameLen, u8 kind, u8 pad[3],
//            char name[nameLen], u64 value}
//   reloc  = numRelocs records: {u32 codeOff, u32 symIdx, i64 addend}
//   code   = concatenated per-script machine code
//   data   = concatenated data blobs (cstr/u16/const words)
inline constexpr size_t kAotHeaderSize = 120;

} // namespace xyo::native
