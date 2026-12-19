// JIT backend contract. No LLVM headers or LLVM types are exposed here.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace xyo {
class Thread;
class Runtime;
class Blocks;
struct Block;
struct CompiledScript;
struct MegaDispatchCode;
namespace ir { struct ScratchNumericKernel; struct ScratchCompilationUnit; }
namespace wasm { struct HotCode; }

// Callable shared-CFG numeric kernel. The backend owns executable code for
// the JitEngine lifetime; a thread owns only its independent continuation.
struct NumericJitCode {
    std::shared_ptr<const ir::ScratchNumericKernel> kernel;
    std::function<uint64_t(uint64_t*, uint64_t*)> run;
};

// Prepared native code is independent of mutable Scratch state. Its
// finish() method may run on a compilation worker, while the interpreter
// continues on the main thread.
class PendingJitCompilation {
public:
    virtual ~PendingJitCompilation() = default;
    virtual std::unique_ptr<CompiledScript> finish() = 0;
};

class JitBackend {
public:
    virtual ~JitBackend() = default;
    virtual bool ok() const = 0;
    // A null result is a compilation failure: JitEngine falls back to the
    // interpreter and remembers unsupported scripts.
    virtual std::unique_ptr<CompiledScript> compile(
        Thread&, Runtime&, const Block* top, uint64_t serial,
        const ir::ScratchCompilationUnit& source) = 0;
    // The backend may emit an immutable IR snapshot on the owning thread.
    // The returned task must not access Thread, Runtime, Blocks, or GC while
    // running finish() in the worker. Unsupported backends return nullptr.
    virtual std::unique_ptr<PendingJitCompilation> prepareAsync(
        Thread&, Runtime&, const Block*, uint64_t) { return {}; }

    // Optional synchronous, opt-in shared-CFG compilation. Ordinary JIT
    // compilation remains available when this returns nullptr.
    // Optional atomic procedure compilation used by the browser-WASM native
    // backend. This is intentionally separate from top-level script compile:
    // a warp procedure can execute synchronously even when its caller needs
    // ordinary scheduler yields. Unsupported backends return nullptr.
    virtual std::shared_ptr<wasm::HotCode> compileProcedure(
        Thread&, Runtime&, Blocks&, const std::string& proccode,
        uint64_t serial) { return {}; }

    virtual std::shared_ptr<NumericJitCode> compileNumeric(
        std::shared_ptr<const ir::ScratchNumericKernel>,
        uint64_t) { return {}; }

    // Opt-in: a single native switch(pc) for a small group of independent
    // non-yielding Scratch threads. Unsupported backends return nullptr.
    virtual std::shared_ptr<MegaDispatchCode> compileMegaDispatch(
        const std::vector<Thread*>&, Runtime&, uint64_t) { return {}; }
    // Stackless, per-Thread-PC repeat continuation. Never uses a Fiber.
    virtual std::shared_ptr<MegaDispatchCode> compileMegaYieldBatch(
        const std::vector<Thread*>&, Runtime&, uint64_t) { return {}; }

    // Optional native-object support for the pre-existing AOT format.
    // WebAssembly backends may reject native objects without affecting JIT.
    virtual bool addObjectFile(const void* bytes, size_t size) = 0;
    virtual void* lookupSymbol(const std::string& name) = 0;
};

std::unique_ptr<JitBackend> createJitBackend();
} // namespace xyo
