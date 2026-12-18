// Experimental standalone prototype, not connected to the product. IR inspection
// only: the syntactic subset, mayYield gate and slot allowlist are not proof that
// this IR is executable or that untrusted SB3 parsing is a security boundary.
#include "browser_ir_api.h"
#include "aot_emit.hpp"
#include "jit.hpp"
#include "mega_goto.hpp"
#include "mega_partial.hpp"
#include "stackless_coro_lower.hpp"
#include "llvm_compat.hpp"
#include "engine/runtime.hpp"
#include "ir/scratch_pipeline.hpp"
#include "load/sb3.hpp"
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Triple.h>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "core/sstr.hpp"
#include "core/value.hpp"
#include "gpu/gpu_compile.hpp"
#include "gpu/gpu_webgpu.hpp"

namespace xyo {
bool jitEmitScript(llvm::Module&, llvm::LLVMContext&, Runtime&, Target*, Blocks*,
                   const std::string&, const std::string&, CompiledScript&,
                   JitPinned&, std::vector<std::string>&,
                   std::map<std::string, std::string>&, AotEmit* = nullptr,
                   const Block* = nullptr,
                   const ir::ScratchCompilationUnit* = nullptr,
                   bool = false);
}
struct XyoBrowserIrResult { std::string ir, metadata, error; bool ok = false; };

// Hex preserves arbitrary bytes (including embedded NUL), not a C string.
static std::string hexBytes(const std::string& input) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out; out.reserve(input.size() * 2);
    for (unsigned char c : input) { out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
    return out;
}
static std::string quoteJson(const std::string& input) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : input) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(char(c)); }
        else if (c < 0x20 || c >= 0x80) { out += "\\u00"; out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
        else out.push_back(char(c));
    }
    return out + '"';
}
static std::string targetTripleString(const llvm::Module& module) {
#if LLVM_VERSION_MAJOR >= 20
    return module.getTargetTriple().str();
#else
    return module.getTargetTriple();
#endif
}
// This partial diagnostic fingerprint is NOT an ABI-compatibility proof or authentication.
static std::string descriptor(const llvm::Module& module) {
    std::string s = "xyo-browser-ir-abi-v2;llvm=" LLVM_VERSION_STRING ";triple=" + targetTripleString(module) +
        ";layout=" + module.getDataLayoutStr();
    auto add = [&](const char* key, size_t value) { s += ';'; s += key; s += '='; s += std::to_string(value); };
    add("ptr_size", sizeof(void*)); add("ptr_align", alignof(void*));
    add("ctx_size", sizeof(xyo::JitCtx)); add("ctx_align", alignof(xyo::JitCtx));
    add("ctx_thread", offsetof(xyo::JitCtx, thread)); add("ctx_target", offsetof(xyo::JitCtx, target));
    add("ctx_runtime", offsetof(xyo::JitCtx, runtime));
    add("ctx_coro_handle", offsetof(xyo::JitCtx, coroHandle));
    add("ctx_coro_frame", offsetof(xyo::JitCtx, coroFrame));
    add("ctx_coro_frame_size", offsetof(xyo::JitCtx, coroFrameSize));
    add("ctx_wait_start", offsetof(xyo::JitCtx, waitStartMs));
    add("ctx_wait_duration", offsetof(xyo::JitCtx, waitDurationMs));
    add("ctx_wait_immediate", offsetof(xyo::JitCtx, waitImmediate));
    add("ctx_glide_start", offsetof(xyo::JitCtx, glideStartMs));
    add("ctx_glide_active", offsetof(xyo::JitCtx, glideActive));
    add("ctx_var_slots", offsetof(xyo::JitCtx, varSlotData));
    add("variable_size", sizeof(xyo::Variable)); add("variable_align", alignof(xyo::Variable));
    add("variable_value", offsetof(xyo::Variable, value)); add("variable_list", offsetof(xyo::Variable, list));
    add("value_size", sizeof(xyo::Value)); add("value_align", alignof(xyo::Value));
    add("sstr_size", sizeof(xyo::SStr)); add("sstr_align", alignof(xyo::SStr));
    add("sstr_len", offsetof(xyo::SStr, len)); add("sstr_num_cache", offsetof(xyo::SStr, numCache));
    add("sstr_num_state", offsetof(xyo::SStr, numState));
    // NaN-boxing tag constants: a runtime rebuilt with different tags but an
    // identical struct layout must NOT compare equal (same-layout/different-tag
    // rebuild would otherwise validate while producing invalid boxed bits).
    auto addHex = [&](const char* key, uint64_t value) {
        char buf[17];
        std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(value));
        s += ';'; s += key; s += '='; s += buf;
    };
    addHex("tag_base", xyo::val::kTagBase); addHex("tag_str", xyo::val::kTagStr);
    addHex("tag_color", xyo::val::kTagColor); addHex("tag_nan", xyo::val::kNan);
    addHex("tag_false", xyo::val::kFalse); addHex("tag_true", xyo::val::kTrue);
    addHex("tag_emptystr", xyo::val::kEmptyStr); addHex("tag_undefined", xyo::val::kUndefined);
    addHex("tag_ptrmask", xyo::val::kPtrMask);
    // Emitted-code contract for the one helper this subset can reference.
    // Both sides record the identical literal; any signature drift mismatches.
    s += ";helper_xyo_varslot_init=void(ptr,i64,ptr,ptr,i32)";
    s += ";helper_xyo_to_num=double(i64)";
    return s;
}
static std::string fnv64(const std::string& input) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : input) { h ^= c; h *= 1099511628211ull; }
    char buf[17]; std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return buf;
}
static std::string buildMetadata(const llvm::Module& module, const xyo::AotEmit& aot, const std::string& hat, const std::string& entry, bool coroutine, bool mlirFrontend, bool megaGotoFused, size_t megaPartialInlined) {
    const auto abi = descriptor(module);
    std::string out = "{\"version\":1,\"targetIndex\":" + std::to_string(aot.targetIndex) +
        ",\"hat\":" + quoteJson(hat) +
        ",\"entry\":" + quoteJson(entry) +
        ",\"coroutine\":" + std::string(coroutine ? "true" : "false") +
        ",\"mlirFrontend\":" + std::string(mlirFrontend ? "true" : "false") +
        ",\"megaGotoFused\":" + std::string(megaGotoFused ? "true" : "false") +
        ",\"megaPartialInlined\":" + std::to_string(megaPartialInlined) +
        ",\"targetTriple\":" + quoteJson(targetTripleString(module)) +
        ",\"dataLayout\":" + quoteJson(module.getDataLayoutStr()) +
        ",\"abiDescriptor\":" + quoteJson(abi) + ",\"abiFingerprintFNV1a64\":" + quoteJson(fnv64(abi)) +
        ",\"slots\":[";
    bool first = true;
    for (const auto& slot : aot.slots) {
        if (!first) out += ','; first = false;
        out += "{\"kind\":" + std::to_string(static_cast<unsigned>(slot.kind)) +
            ",\"global\":" + quoteJson(slot.global) + ",\"keyHex\":" + quoteJson(hexBytes(slot.key)) + "}";
    }
    return out + "]}";
}

namespace {
// Strict fail-closed ZIP preflight. ZipReader::extract resizes its output to
// the untrusted central-directory uncompressedSize before validating it, so a
// patched multi-GiB size would OOM/abort the Wasm runtime. Bound every such
// allocation here, mirroring ZipReader::open/extract acceptance (stored and
// deflate entries only), without allocating. Any deviation rejects.
bool preflightZip(const uint8_t* data, size_t size, std::string& error) {
    auto fail = [&](const char* msg) { error = msg; return false; };
    if (!data || size < 22) return fail("zip too small");
    auto rd16 = [](const uint8_t* p) -> uint32_t {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8);
    };
    auto rd32 = [](const uint8_t* p) -> uint32_t {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
               (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    };
    // Same EOCD scan window as ZipReader::open.
    size_t scanStart = size > 22 + 0xFFFF ? size - 22 - 0xFFFF : 0;
    size_t pos = size;
    for (size_t i = size - 22 + 1; i-- > scanStart;) {
        if (data[i] == 0x50 && data[i + 1] == 0x4B &&
            data[i + 2] == 0x05 && data[i + 3] == 0x06) {
            pos = i;
            break;
        }
    }
    if (pos == size) return fail("zip EOCD not found");
    uint32_t cdCount = rd16(data + pos + 10);
    uint32_t cdOffset = rd32(data + pos + 16);
    if (cdCount == 0 || cdCount > 4096) return fail("bad zip entry count");
    if (cdOffset > size) return fail("bad zip central offset");
    const uint8_t* p = data + cdOffset;
    const uint8_t* end = data + size;
    uint64_t totalUncompressed = 0;
    bool sawProjectJson = false;
    std::vector<std::string> names;
    names.reserve(cdCount);
    for (uint32_t i = 0; i < cdCount; ++i) {
        size_t remaining = size_t(end - p);
        if (remaining < 46 || rd32(p) != 0x02014B50) return fail("bad zip entry");
        uint32_t method = rd16(p + 10);
        if (method != 0 && method != 8) return fail("unsupported zip method");
        uint32_t compSize = rd32(p + 20);
        uint32_t uncompSize = rd32(p + 24);
        uint32_t nameLen = rd16(p + 28);
        uint32_t extraLen = rd16(p + 30);
        uint32_t commentLen = rd16(p + 32);
        uint32_t localOff = rd32(p + 42);
        if (nameLen == 0 || nameLen > 1024) return fail("bad zip name length");
        size_t tail = 46ull + nameLen + extraLen + commentLen;
        if (tail > remaining) return fail("zip entry overruns input");
        std::string name(reinterpret_cast<const char*>(p + 46), nameLen);
        for (const auto& seen : names) {
            if (seen == name) return fail("duplicate zip entry");
        }
        names.push_back(name);
        if (localOff + 30 < localOff || localOff + 30 > size) return fail("bad zip local offset");
        if (compSize > size) return fail("bad zip compressed size");
        if (uncompSize > 16u * 1024u * 1024u) return fail("zip entry too large");
        totalUncompressed += uncompSize;
        if (totalUncompressed > 64u * 1024u * 1024u) return fail("zip total too large");
        if (method == 0 && compSize != uncompSize) return fail("stored size mismatch");
        if (name == "project.json") sawProjectJson = true;
        p += tail;
    }
    if (!sawProjectJson) return fail("project.json not found");
    return true;
}
} // namespace


extern "C" void xyo_browser_ir_set_trace(int enabled) {
    setenv("XYO_JIT_CORO_TRACE", enabled ? "1" : "0", 1);
}

extern "C" XyoBrowserIrResult* xyo_browser_ir_compile(
        const uint8_t* data, size_t size, int requestedTarget, const char* requestedHat,
        const char* requestedEntry) {
    auto r = std::make_unique<XyoBrowserIrResult>();
    auto fail = [&](const std::string& msg) { r->error = msg; return r.release(); };
    if (!data || !size || size > 16u * 1024u * 1024u) return fail("invalid input size");
    std::string zipError;
    if (!preflightZip(data, size, zipError)) return fail("zip preflight rejected: " + zipError);
    xyo::Runtime rt;
    auto loaded = xyo::loadSb3File(rt, data, size);
    if (!loaded.ok) return fail("load failed: " + loaded.error);
    xyo::Target* target = nullptr;
    std::string top;
    uint32_t ti = 0, selected = 0, scripts = 0;
    const bool selective = requestedHat && *requestedHat;
    for (auto* t : rt.targets) {
        if (t && t->isOriginal && t->blocks) {
            for (const auto& id : t->blocks->getScripts()) {
                auto* b = t->blocks->getBlock(id);
                if (!b) continue;
                if (selective) {
                    if (int(ti) == requestedTarget && id == requestedHat) {
                        target = t; top = id; selected = ti;
                    }
                    continue;
                }
                if (b->opcode != "event_whenflagclicked") continue;
                ++scripts;
                if (target) return fail("more than one green flag script");
                target = t; top = id; selected = ti;
            }
        }
        ++ti;
    }
    if (selective) {
        if (!target) return fail("requested script not found");
    } else if (scripts != 1 || !target) {
        return fail("expected exactly one green flag script");
    }
    auto* hat = target->blocks->getBlock(top);
#if defined(__EMSCRIPTEN__)
    // A browser side module cannot use GPU program objects allocated inside
    // this compiler instance. Prefer the exact shared interpreter/WASM
    // HotSpot path for GPU-admissible counted loops; control_repeat there
    // delegates the whole loop to the WebGPU executor. Keep LLVM compilation
    // on hosts without WebGPU (including Node-based tests), where the same
    // loop runs as an exact CPU fallback.
    if (xyo::gpu::webgpuExecSupported()) {
        auto inWarpProcedure = [&](const xyo::Block* block) {
            const xyo::Block* cursor = block;
            for (int depth = 0; cursor && depth < 128; ++depth) {
                if (cursor->opcode == "procedures_definition") {
                    const xyo::BlockInput* protoInput = cursor->inputs.find("custom_block");
                    const xyo::Block* proto = protoInput ?
                        target->blocks->getBlock(!protoInput->block.empty() ? protoInput->block : protoInput->shadow) : nullptr;
                    return proto && proto->mutation && proto->mutation->warp();
                }
                if (cursor->parent.empty()) return false;
                cursor = target->blocks->getBlock(cursor->parent);
            }
            return false;
        };
        for (const auto& [id, block] : target->blocks->allBlocks()) {
            (void)id;
            if (block.opcode != "control_repeat" || !inWarpProcedure(&block)) continue;
            std::string gpuWhy;
            if (xyo::gpu::compileParallelLoop(target->blocks, &block, &gpuWhy))
                return fail("GPU-admissible repeat delegated to WebGPU interpreter path");
        }
    }
#endif
    // The compiler admission boundary is jitEmitScript itself plus the
    // runtime ABI gates below. Do not duplicate a narrow syntactic subset here:
    // doing so prevented valid non-yielding Scratch programs from using the
    // browser LLVM path even though the real compiler can lower them.

    LLVMInitializeWebAssemblyTargetInfo();
    LLVMInitializeWebAssemblyTarget();
    LLVMInitializeWebAssemblyTargetMC();
    LLVMInitializeWebAssemblyAsmPrinter();
    llvm::Triple triple("wasm32-unknown-emscripten");
    std::string error;
    const auto* backend = llvm::TargetRegistry::lookupTarget(xyo::llvmc::tripleArg(triple), error);
    if (!backend) return fail("target lookup: " + error);
    llvm::TargetOptions options;
    std::unique_ptr<llvm::TargetMachine> tm(backend->createTargetMachine(
        xyo::llvmc::tripleArg(triple), "generic", "", options, llvm::Reloc::PIC_));
    if (!tm) return fail("cannot create wasm32 TargetMachine");
    llvm::LLVMContext context;
    llvm::Module module("xyo_browser_ir", context);
    module.setTargetTriple(xyo::llvmc::tripleArg(triple));
    module.setDataLayout(tm->createDataLayout());
    xyo::CompiledScript compiled;
    xyo::JitPinned pinned;
    xyo::AotEmit aot;
    aot.targetIndex = selected;
    aot.browserCoroutines = true;
    // The browser compiler instance is dedicated to coroutine-capable side
    // modules. Native mega presets normally set this process-wide experiment;
    // wasm has no host shell environment in which the embedder can do so.
    setenv("XYO_JIT_CORO_GENERAL", "1", 1);
    // The browser compiler uses the same MLIR-style frontend as native Mega
    // when its verifier accepts the script. Browser execution still validates
    // the resulting LLVM ABI before linking the wasm side module.
    setenv("XYO_MLIR", "1", 1);
    setenv("XYO_JIT_MEGA_PARTIAL", "1", 1);
    std::string entryName = "xyo_browser_script";
    if (requestedEntry && *requestedEntry) {
        entryName = requestedEntry;
        if (entryName.size() > 128) return fail("entry name too long");
        for (char ch : entryName) {
            const unsigned char c = static_cast<unsigned char>(ch);
            if (!(c == '_' || (c >= '0' && c <= '9') ||
                  (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
                return fail("invalid entry name");
        }
        // Independent dlopened side modules otherwise export identical
        // xyo_aot_slot_N globals. Use the validated unique entry name as a
        // module-local suffix instead of rewriting LLVM IR textually.
        constexpr char prefix[] = "xyo_browser_script";
        if (entryName.rfind(prefix, 0) == 0 && entryName.size() > sizeof(prefix) - 1)
            aot.symbolSuffix = entryName.substr(sizeof(prefix) - 1);
        else
            aot.symbolSuffix = "_" + entryName;
    }
    std::vector<std::string> pending;
    std::map<std::string, std::string> procs;
    if (!xyo::jitEmitScript(module, context, rt, target, target->blocks, top,
                            entryName, compiled, pinned, pending, procs, &aot))
        return fail("jitEmitScript rejected script");
    // Browser wasm cannot suspend generated code in the middle of a helper
    // call through a native Fiber. Reuse xyo's native switched-resume LLVM
    // coroutine lowering instead: the scheduler calls the exported entry,
    // resume and done functions at explicit Scratch continuation boundaries.
    // Procedure bodies emitted into the same module are fused or lowered as
    // sibling coroutines; unsupported graphs still fail closed. Browser
    // wasm cannot host native Fibers, but it can call the exported resume/done
    // entry points once per Scratch scheduler turn through xyo_compiled_script.
    const bool narrowCoro = xyo::stackless::eligible(*target->blocks, *hat);
    const bool generalCoro = !narrowCoro &&
        xyo::stackless::generalCandidate(*target->blocks, *hat);
    bool coroutine = false;
    bool megaGotoFused = false;
    size_t megaPartialInlined = 0;
    if (!(narrowCoro || generalCoro) && !procs.empty()) {
        // Browser compilation is ahead-of-time rather than ORC-tiered, but the
        // intra-script Mega transformations are still applicable before the IR
        // is handed to wasm llc. Use the native all-or-nothing procedure-graph
        // fusion first and the bounded partial fusion as its exact fallback.
        const auto mega = xyo::mega_goto::fuse(module, entryName, procs, true);
        megaGotoFused = mega.fused;
        if (!megaGotoFused) {
            const auto partial = xyo::mega_partial::fuse(module, procs);
            megaPartialInlined = partial.inlined;
            if (!partial.valid) return fail("invalid LLVM module after mega-partial fusion");
        }
    }
    if (narrowCoro || generalCoro) {
        bool ready = true;
        if (generalCoro && !procs.empty()) {
            const auto fused = xyo::mega_goto::fuse(
                module, entryName, procs, true, 8192);
            megaGotoFused = megaGotoFused || fused.fused;
            ready = fused.fused ||
                std::string_view(fused.reason) == "no-reachable-procedure-calls";
            if (!ready && xyo::stackless::recursionEnabled()) {
                std::vector<std::string> procSymbols;
                procSymbols.reserve(procs.size());
                for (const auto& [key, symbol] : procs) {
                    (void)key;
                    procSymbols.push_back(symbol);
                }
                coroutine = xyo::stackless::lowerRecursive(
                    module, entryName, procSymbols, true, true);
                if (coroutine) ready = true;
            }
        }
        if (ready && !coroutine)
            coroutine = xyo::stackless::lower(module, entryName);
    }
    {
        // llvm.coro.* intrinsics are IR-level abstractions: llc does not expand
        // them by itself. Non-coroutine scripts also need the native backend's
        // IR-level optimization pipeline; wasm llc alone does not perform the
        // IPO/inlining/scalar cleanup that the native ORC path relies on.
        llvm::PassBuilder passBuilder;
        llvm::LoopAnalysisManager loopAnalysis;
        llvm::FunctionAnalysisManager functionAnalysis;
        llvm::CGSCCAnalysisManager cgsccAnalysis;
        llvm::ModuleAnalysisManager moduleAnalysis;
        passBuilder.registerModuleAnalyses(moduleAnalysis);
        passBuilder.registerCGSCCAnalyses(cgsccAnalysis);
        passBuilder.registerFunctionAnalyses(functionAnalysis);
        passBuilder.registerLoopAnalyses(loopAnalysis);
        passBuilder.crossRegisterProxies(loopAnalysis, functionAnalysis,
                                         cgsccAnalysis, moduleAnalysis);
        auto passes = passBuilder.buildPerModuleDefaultPipeline(
            llvm::OptimizationLevel::O2);
        passes.run(module, moduleAnalysis);
    }
    if (!coroutine) {
        auto rejected = [&](const std::string& message) {
            llvm::raw_string_ostream rejectedStream(r->ir);
            module.print(rejectedStream, nullptr);
            rejectedStream.flush();
            return fail(message);
        };
        if (compiled.hasRecursiveProcedure && compiled.mayYield &&
            !compiled.cooperativeOnly)
            return rejected("recursive procedure rejected without browser coroutine lowering");
        if (compiled.hasUnboundedLoop)
            return rejected("potentially non-terminating loop rejected without browser coroutine lowering");
        if (compiled.mayYield && !compiled.cooperativeOnly)
            return rejected("yielding script rejected without browser coroutine lowering mayYield=" + std::to_string(compiled.mayYield) + " cooperativeOnly=" + std::to_string(compiled.cooperativeOnly));
    }
    for (const auto& slot : aot.slots) {
        // VarId/Name keys become C strings at bind time; NUL would truncate
        // or be rejected there. BlockCached keys use \x01 as the target
        // separator but must not otherwise contain NUL. StrLit keys carry an
        // explicit length and may preserve NUL.
        if ((slot.kind == xyo::AotSlotKind::VarId ||
             slot.kind == xyo::AotSlotKind::Name ||
             slot.kind == xyo::AotSlotKind::BlockCached) &&
            slot.key.find('\0') != std::string::npos)
            return fail("C-string slot key must not contain NUL");
    }
    std::string diagnostics;
    llvm::raw_string_ostream errors(diagnostics);
    if (llvm::verifyModule(module, &errors)) {
        errors.flush(); return fail("invalid LLVM module: " + diagnostics);
    }
    llvm::raw_string_ostream stream(r->ir);
    module.print(stream, nullptr);
    stream.flush();
    r->metadata = buildMetadata(module, aot, top, entryName, coroutine, compiled.mlirFrontend,
                                megaGotoFused, megaPartialInlined);
    r->ok = true;
    return r.release();
}
extern "C" int xyo_browser_ir_ok(const XyoBrowserIrResult* r) { return r && r->ok; }
extern "C" const char* xyo_browser_ir_text(const XyoBrowserIrResult* r) { return r ? r->ir.c_str() : ""; }
extern "C" const char* xyo_browser_ir_metadata(const XyoBrowserIrResult* r) { return r ? r->metadata.c_str() : ""; }
extern "C" const char* xyo_browser_ir_error(const XyoBrowserIrResult* r) { return r ? r->error.c_str() : "null result"; }
extern "C" void xyo_browser_ir_destroy(XyoBrowserIrResult* r) { delete r; }
