// LLVM-free build configuration. A future Binaryen backend can replace
// this file while preserving the backend-neutral JitEngine interface.
#include "backend.hpp"
#include <cstring>
#include <cstdlib>
#include "jit.hpp"
namespace xyo {
class NullJitBackend final : public JitBackend {
public:
    bool ok() const override { return false; }
    std::unique_ptr<CompiledScript> compile(
        Thread&, Runtime&, const Block*, uint64_t,
        const ir::ScratchCompilationUnit&) override { return nullptr; }
    bool addObjectFile(const void*, size_t) override { return false; }
    void* lookupSymbol(const std::string&) override { return nullptr; }
};
std::unique_ptr<JitBackend> createNativeBackend();

std::unique_ptr<JitBackend> createJitBackend() {
    // XYO_JIT_BACKEND=native で LLVM 非依存の x86-64 直接 lowering へ
    // 切り替える（既定は従来通り。native が扱えないスクリプトは
    // compile が nullptr を返し、interpreter へフォールバックする）。
    if (const char* backend = std::getenv("XYO_JIT_BACKEND");
        backend && std::strcmp(backend, "native") == 0)
        return createNativeBackend();
    return std::make_unique<NullJitBackend>();
}
} // namespace xyo
