// Non-LLVM AOT entry points. For the native x86-64 backend
// (XYO_JIT_BACKEND_NATIVE) compileProject delegates to
// xyo::native::compileProjectAot which emits a self-contained "XYONAT01"
// object; the object-file / self-executable helpers are backend-agnostic
// (they only append bytes + a footer) and are implemented for real here.
// Other non-LLVM backends (wasm/none) keep the "requires LLVM" error.
#include "aot.hpp"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cwchar>
#elif defined(__linux__) || defined(__APPLE__)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../core/fileio.hpp"

#ifdef XYO_JIT_BACKEND_NATIVE
#include "../jit/native/aot_native.hpp"
#endif

namespace xyo::aot {
namespace {

constexpr uint64_t kFooterMagic = 0x3130544f41594f58ull; // "XYOAOT01"
constexpr size_t kFooterSize = sizeof(uint64_t) * 4;

struct Footer {
    uint64_t magic;
    uint64_t sb3Len;
    uint64_t objLen;
    uint64_t hash;
};

/// 実行中バイナリを outPath へコピーする（src/aot/aot.cpp と同一ロジック）。
bool copySelf(const std::string& outPath, std::string* why) {
#ifdef _WIN32
    const std::string self = selfExePath();
    if (self.empty()) {
        if (why) *why = "cannot locate the running executable";
        return false;
    }
    const std::wstring src = pathFromUtf8(self).wstring();
    const std::wstring dst = pathFromUtf8(outPath).wstring();
    if (!CopyFileW(src.c_str(), dst.c_str(), TRUE)) {
        if (why) *why = "CopyFile failed";
        return false;
    }
    return true;
#elif defined(__linux__) || defined(__APPLE__)
    const std::string self = selfExePath();
    std::FILE* in = fopenUtf8(self.c_str(), "rb");
    if (!in) {
        if (why) *why = "cannot open the running executable";
        return false;
    }
    std::FILE* out = fopenUtf8(outPath.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        if (why) *why = "cannot create output";
        return false;
    }
    std::vector<uint8_t> buf(1 << 20);
    bool ok = true;
    for (;;) {
        const size_t r = std::fread(buf.data(), 1, buf.size(), in);
        if (r) {
            if (std::fwrite(buf.data(), 1, r, out) != r) { ok = false; break; }
        }
        if (r < buf.size()) {
            if (std::ferror(in)) ok = false;
            break;
        }
    }
    if (std::fclose(in) != 0) ok = false;
    if (std::fclose(out) != 0) ok = false;
    if (!ok && why) *why = "copy failed";
    return ok;
#else
    if (why) *why = "self-executable output is unsupported on this platform";
    return false;
#endif
}

/// 出力先が実行中のバイナリ自身か。
bool isSelf(const std::string& outPath) {
    const std::string self = selfExePath();
    if (self.empty()) return false;
#ifdef _WIN32
    const std::wstring sw = pathFromUtf8(self).wstring();
    const std::wstring ow = pathFromUtf8(outPath).wstring();
    wchar_t a[MAX_PATH * 4], b[MAX_PATH * 4];
    if (GetFullPathNameW(sw.c_str(), MAX_PATH * 4, a, nullptr) == 0)
        return false;
    if (GetFullPathNameW(ow.c_str(), MAX_PATH * 4, b, nullptr) == 0)
        return false;
    return _wcsicmp(a, b) == 0;
#else
    struct stat a {}, b {};
    return ::stat(self.c_str(), &a) == 0 &&
           ::stat(outPath.c_str(), &b) == 0 && a.st_dev == b.st_dev &&
           a.st_ino == b.st_ino;
#endif
}

bool appendPayload(const std::string& path, const void* sb3, size_t sb3Len,
                   const BuildResult& build, uint64_t projectHash,
                   std::string* why) {
    std::FILE* f = fopenUtf8(path.c_str(), "ab");
    if (!f) {
        if (why) *why = "cannot open output for append";
        return false;
    }
    const Footer ftr{kFooterMagic, sb3Len, build.object.size(),
                     projectHash};
    bool ok = std::fwrite(sb3, 1, sb3Len, f) == sb3Len &&
              std::fwrite(build.object.data(), 1, build.object.size(), f) ==
                  build.object.size() &&
              std::fwrite(&ftr, 1, sizeof(ftr), f) == sizeof(ftr);
    if (std::fclose(f) != 0) ok = false;
    if (!ok && why) *why = "append failed";
    return ok;
}

} // namespace

bool compileProject(Runtime& rt, uint64_t projectHash, BuildResult& out,
                    std::string* why, const ProgressCallback& progress) {
#ifdef XYO_JIT_BACKEND_NATIVE
    return xyo::native::compileProjectAot(rt, projectHash, out, why, progress);
#else
    (void)rt; (void)projectHash; (void)out; (void)progress;
    if (why) *why = "AOT requires the LLVM or native backend";
    return false;
#endif
}

uint64_t hashBytes(const void* p, size_t n) {
    const auto* bytes = static_cast<const unsigned char*>(p);
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < n; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

bool writeObjectFile(const std::string& path, const BuildResult& build,
                     std::string* why) {
    std::FILE* f = fopenUtf8(path.c_str(), "wb");
    if (!f) {
        if (why) *why = "cannot create object file";
        return false;
    }
    const bool ok = std::fwrite(build.object.data(), 1,
                                build.object.size(), f) ==
                    build.object.size();
    if (std::fclose(f) != 0 || !ok) {
        if (why) *why = "object write failed";
        return false;
    }
    return true;
}

bool writeExecutable(const std::string& outPath, const void* sb3,
                     size_t sb3Len, const BuildResult& build,
                     uint64_t projectHash, std::string* why) {
    if (isSelf(outPath)) {
        if (why) *why = "output would overwrite the running binary";
        return false;
    }
    if (!copySelf(outPath, why)) return false;
    if (!appendPayload(outPath, sb3, sb3Len, build, projectHash, why))
        return false;
#ifndef _WIN32
    ::chmod(outPath.c_str(), 0755);
#endif
    return true;
}

bool readSelf(std::vector<uint8_t>& sb3, std::vector<uint8_t>& object,
              uint64_t* projectHash) {
    const std::string self = selfExePath();
    if (self.empty()) return false;
    std::FILE* f = fopenUtf8(self.c_str(), "rb");
    if (!f) return false;
    bool ok = false;
    do {
        if (std::fseek(f, 0, SEEK_END) != 0) break;
        const long size = std::ftell(f);
        if (size <= long(sizeof(Footer))) break;
        Footer ftr{};
        if (std::fseek(f, size - long(sizeof(Footer)), SEEK_SET) != 0) break;
        if (std::fread(&ftr, 1, sizeof(ftr), f) != sizeof(ftr)) break;
        if (ftr.magic != kFooterMagic) break;
        const uint64_t payload = ftr.sb3Len + ftr.objLen;
        if (payload > uint64_t(size) - sizeof(Footer)) break;
        if (std::fseek(f,
                       long(uint64_t(size) - sizeof(Footer) - payload),
                       SEEK_SET) != 0)
            break;
        sb3.assign(size_t(ftr.sb3Len), 0);
        object.assign(size_t(ftr.objLen), 0);
        if (!sb3.empty() &&
            std::fread(sb3.data(), 1, sb3.size(), f) != sb3.size())
            break;
        if (!object.empty() &&
            std::fread(object.data(), 1, object.size(), f) != object.size())
            break;
        if (projectHash) *projectHash = ftr.hash;
        ok = true;
    } while (false);
    std::fclose(f);
    if (!ok) {
        sb3.clear();
        object.clear();
    }
    return ok;
}

} // namespace xyo::aot
