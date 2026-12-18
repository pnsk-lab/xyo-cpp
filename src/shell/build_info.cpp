// xyo-cpp: ランチャー「ビルド情報」の収集実装。
// 静的項目はコンパイル時定義、GPU 項目は probeGlGpu/probeVulkanGpu の
// 実行時プローブ結果を使う。プローブ未実施の項目は「未検出」と表示する。
#include "build_info.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef XYO_JIT
#include "../jit/jit.hpp"
#endif

#if defined(XYO_HAVE_SDL2) && defined(XYO_PEN_GL)
#include <SDL.h>
#define GL_GLEXT_PROTOTYPES
#if defined(__APPLE__)
#include <OpenGL/gl3.h>
#else
#include <GL/gl.h>
#include <GL/glext.h>
#endif
#endif

#if defined(XYO_GPU_VULKAN)
#include "../gpu/gpu_vulkan.hpp"
#endif

namespace xyo {
namespace {

bool envOn(const char* name) {
    const char* e = std::getenv(name);
    return e && e[0] && e[0] != '0';
}
/// getenv が非 NULL（値は何でも）— XYO_PEN_CPU/XYO_FX_CPU は存在だけで無効。
bool envPresent(const char* name) { return std::getenv(name) != nullptr; }
/// 値の先頭が '0' — XYO_GPU=0 / XYO_GPU_VK=0 はこの形で無効化する。
bool envZero(const char* name) {
    const char* e = std::getenv(name);
    return e && e[0] == '0';
}
/// 値の先頭が '1' — XYO_PEN_FSR / XYO_DLSS_REAL の有効化条件。
bool envFlag1(const char* name) {
    const char* e = std::getenv(name);
    return e && e[0] == '1';
}
const char* envStr(const char* name) {
    const char* e = std::getenv(name);
    return (e && *e) ? e : nullptr;
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// gpuComputeAllowed / GlFsrPen と同じソフトウェア GL 判定。
bool glRendererIsSoftware(const std::string& renderer) {
    const std::string rn = lower(renderer);
    return rn.find("llvmpipe") != std::string::npos ||
           rn.find("softpipe") != std::string::npos ||
           rn.find("swrast") != std::string::npos ||
           rn.find("swiftshader") != std::string::npos ||
           rn.find("software") != std::string::npos ||
           rn.find("basic render") != std::string::npos;
}

/// SDL レンダラ名が OpenGL 系か（initGlPen の "opengl"/"opengles" 判定）。
bool sdlRendererIsGl(const std::string& name) {
    const std::string rn = lower(name);
    return rn.find("opengl") != std::string::npos ||
           rn.find("opengles") != std::string::npos;
}

std::string glVersionString(int major, int minor) {
    if (major > 0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d.%d", major, minor);
        return buf;
    }
    return {};
}

const char* jitBackendName() {
#ifdef XYO_JIT_BACKEND_NAME
    return XYO_JIT_BACKEND_NAME;
#else
    return nullptr;
#endif
}

bool jitBackendIsLlvm() {
#ifdef XYO_JIT
    const char* b = jitBackendName();
    return b && std::strcmp(b, "llvm") == 0;
#else
    return false;
#endif
}

void add(std::vector<BuildInfoItem>& out, const char* group,
         const char* label, const std::string& value,
         BuildInfoState state = BuildInfoState::Info) {
    BuildInfoItem it;
    it.group = group;
    it.label = label;
    it.value = value;
    it.state = state;
    out.push_back(std::move(it));
}

void addFlag(std::vector<BuildInfoItem>& out, const char* group,
             const char* label, bool on, const char* onText,
             const char* offText = nullptr,
             BuildInfoState offState = BuildInfoState::Ng) {
    if (on) {
        add(out, group, label, onText, BuildInfoState::Ok);
    } else {
        add(out, group, label, offText ? offText : "このビルドでは無効",
            offState);
    }
}

// ---------------------------------------------------------------------------
// 静的項目
// ---------------------------------------------------------------------------

void collectStatic(std::vector<BuildInfoItem>& out) {
    // ---- 基本 ----
    {
        std::string v =
#ifdef XYO_APP_VERSION
            XYO_APP_VERSION
#else
            "不明"
#endif
            ;
#ifdef XYO_BUILD_TYPE
        const char* bt = XYO_BUILD_TYPE;
        if (bt[0]) v += std::string(" (") + bt + ")";
#endif
        add(out, "基本", "バージョン", v, BuildInfoState::Ok);
    }
    {
        const unsigned hc = std::thread::hardware_concurrency();
        add(out, "基本", "CPU スレッド",
            hc ? std::to_string(hc) + " スレッド" : "不明",
            BuildInfoState::Info);
    }
#ifdef XYO_HAVE_QT
    add(out, "基本", "ランチャー", "Qt Quick（この UI）", BuildInfoState::Ok);
#else
    add(out, "基本", "ランチャー", "Qt 無しビルド", BuildInfoState::Ng);
#endif

    // ---- JIT / AOT ----
#ifdef XYO_JIT
    {
        // jit.hpp と同じく「存在するだけ」で無効（=0 でも無効）。
        const bool jitOff = envPresent("XYO_JIT_DISABLE");
        std::string v = jitOff ? "無効化中（インタプリタのみ）"
                               : "有効（HotSpot 既定）";
        if (const char* m = envStr("XYO_JIT_MODE")) v += std::string(" — XYO_JIT_MODE=") + m;
        if (jitOff) v += " — XYO_JIT_DISABLE";
        add(out, "JIT / AOT", "JIT", v,
            jitOff ? BuildInfoState::Warn : BuildInfoState::Ok);
    }
    {
        const char* b = jitBackendName();
        std::string v = b ? b : "不明";
        if (b && std::strcmp(b, "llvm") == 0) v += "（MLIR + ORC）";
        else if (b && std::strcmp(b, "native") == 0) v += "（x86-64 直接）";
        else if (b && std::strcmp(b, "wasm") == 0) v += "（WebAssembly）";
        if (const char* ov = envStr("XYO_JIT_BACKEND"))
            v += std::string(" — 実行時 XYO_JIT_BACKEND=") + ov;
        add(out, "JIT / AOT", "JIT バックエンド", v, BuildInfoState::Ok);
    }
    {
        const char* m = nullptr;
#ifdef XYO_JIT_BACKEND_NAME
        m = XYO_JIT_BACKEND_NAME;
#endif
        std::string v;
        if (m && std::strcmp(m, "llvm") == 0)
            v = "有効（xyo aot / AOT 実行ファイル）";
        else if (m)
            v = std::string("無効（") + m + " バックエンドは AOT 非対応）";
        else
            v = "不明";
        add(out, "JIT / AOT", "AOT", v,
            (m && std::strcmp(m, "llvm") == 0) ? BuildInfoState::Ok
                                               : BuildInfoState::Ng);
    }
#else
    add(out, "JIT / AOT", "JIT", "無効（インタプリタのみ）",
        BuildInfoState::Ng);
    add(out, "JIT / AOT", "JIT バックエンド", "—", BuildInfoState::Ng);
    add(out, "JIT / AOT", "AOT", "無効（JIT ビルドではない）",
        BuildInfoState::Ng);
#endif

#ifdef XYO_SAIKYO
#ifdef XYO_JIT
    if (jitBackendIsLlvm()) {
        add(out, "JIT / AOT", "SAIKYO 閉形式ループ", "有効",
            BuildInfoState::Ok);
    } else {
        add(out, "JIT / AOT", "SAIKYO 閉形式ループ",
            "ライブラリあり・この JIT バックエンドでは未使用",
            BuildInfoState::Info);
    }
#else
    add(out, "JIT / AOT", "SAIKYO 閉形式ループ",
        "ライブラリあり・JIT 無しのため未使用", BuildInfoState::Warn);
#endif
#else
    add(out, "JIT / AOT", "SAIKYO 閉形式ループ", "未コンパイル",
        BuildInfoState::Ng);
#endif

    // ---- GPU ----
    addFlag(out, "GPU", "GPU ペン層（OpenGL）",
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
            true,
#else
            false,
#endif
            "コンパイル済み — 実行時プローブで判定",
            "未コンパイル（OpenGL ペン無し）");
    addFlag(out, "GPU", "GPU エフェクト（GL 3.3+）",
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
            true,
#else
            false,
#endif
            "コンパイル済み — 実行時プローブで判定",
            "未コンパイル");
    addFlag(out, "GPU", "FSR ペン高画質化",
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
            true,
#else
            false,
#endif
            envFlag1("XYO_PEN_FSR") ? "有効化中（XYO_PEN_FSR=1）"
                                    : "対応 — XYO_PEN_FSR=1 で有効化（既定 OFF）",
            "未コンパイル",
            BuildInfoState::Info);

    // GPU 並列ループ: GL compute（play）と Vulkan compute（headless run）
    {
        std::string v =
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
            "GL 4.3 compute — 実行時プローブで判定";
#else
            "未コンパイル（OpenGL compute 無し）";
#endif
        BuildInfoState st =
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
            BuildInfoState::Info;
#else
            BuildInfoState::Ng;
#endif
        if (envZero("XYO_GPU")) st = BuildInfoState::Warn;
        add(out, "GPU", "GPU 並列ループ（GL）", v, st);
    }
    {
        std::string v =
#if defined(XYO_GPU_VULKAN)
            "Vulkan compute — 実行時プローブで判定（headless run 用）";
#else
            "未コンパイル（glslc/Vulkan ヘッダ無し）";
#endif
        BuildInfoState st =
#if defined(XYO_GPU_VULKAN)
            BuildInfoState::Info;
#else
            BuildInfoState::Ng;
#endif
        if (envZero("XYO_GPU") || envZero("XYO_GPU_VK"))
            st = BuildInfoState::Warn;
        add(out, "GPU", "GPU 並列ループ（Vulkan）", v, st);
    }
    {
        std::string v =
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
            "ray/path — GL compute が必要（play --gpu-realtime）";
#else
            "未コンパイル";
#endif
        BuildInfoState st =
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
            BuildInfoState::Info;
#else
            BuildInfoState::Ng;
#endif
        if (envZero("XYO_GPU")) st = BuildInfoState::Warn;
        add(out, "GPU", "GPU リアルタイム（ray/path）", v, st);
    }
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    add(out, "GPU", "DLSS（実 NGX Super Resolution）",
        envFlag1("XYO_DLSS_REAL")
            ? "SDK あり・XYO_DLSS_REAL=1 で有効化中"
            : "SDK あり — XYO_DLSS_REAL=1 + --render-scale で有効化（既定 OFF）",
        envFlag1("XYO_DLSS_REAL") ? BuildInfoState::Ok
                                  : BuildInfoState::Warn);
#else
    add(out, "GPU", "DLSS（実 NGX Super Resolution）", "未コンパイル（SDK 外部導入が必要）",
        BuildInfoState::Ng);
#endif

    // ---- 拡張 / その他 ----
    addFlag(out, "拡張", "SDL2 ウィンドウレンダラ",
#ifdef XYO_HAVE_SDL2
            true, "xyo play / gui",
#else
            false, "ヘッドレスビルド",
#endif
            "ヘッドレスビルド");
    addFlag(out, "拡張", "librsvg（SVG テキスト）",
#ifdef XYO_HAVE_RSVG
            true, "SVG コスチュームの <text> 対応");
#else
            false, "SVG コスチュームの <text> 対応",
            "nanosvg（テキスト無し）", BuildInfoState::Info);
#endif
    addFlag(out, "拡張", "wasm3 拡張",
#ifdef XYO_WASM_EXT
            true, "WASM 拡張プロバイダ");
#else
            false, "WASM 拡張プロバイダ",
            "無効", BuildInfoState::Info);
#endif
    addFlag(out, "拡張", "PLaMo 翻訳拡張",
#ifdef XYO_HAVE_TRANSLATE_CURL
            true, "ローカル PLaMo 3 Translate（libcurl）");
#else
            false, "ローカル PLaMo 3 Translate（libcurl）",
            "libcurl 無し", BuildInfoState::Info);
#endif
    addFlag(out, "拡張", "FluidSynth（MIDI 音楽）",
#ifdef XYO_HAVE_FLUIDSYNTH
            true, "SF3 サウンドフォント対応");
#else
            false, "SF3 サウンドフォント対応",
            "WAV/SBV/MP3 のみ", BuildInfoState::Info);
#endif
#if defined(XYO_HAVE_BINARYEN_C) || defined(XYO_BINARYEN_DLOPEN)
    add(out, "拡張", "Binaryen（xyo wasm）", "有効", BuildInfoState::Ok);
#else
    add(out, "拡張", "Binaryen（xyo wasm）", "ビルトインのみ", BuildInfoState::Info);
#endif
}

// ---------------------------------------------------------------------------
// GPU 項目（プローブ結果で値を確定）
// ---------------------------------------------------------------------------

/// collectStatic が入れたプレースホルダ行をプローブ結果で置き換える。
/// gpu==nullptr のときは「未検出」のまま残す。
void resolveGpuItems(std::vector<BuildInfoItem>& out,
                     const GpuRuntimeInfo* gpu) {
    const bool gpuDisabled = envZero("XYO_GPU");
    const bool penCpu = envPresent("XYO_PEN_CPU");
    const bool fxCpu = envPresent("XYO_FX_CPU");
    const bool gpuForce = envOn("XYO_GPU_SOFTWARE") || envOn("XYO_GPU_FORCE") ||
                          envOn("XYO_TEST_GPU");

    auto find = [&](const char* label) -> BuildInfoItem* {
        for (auto& it : out)
            if (it.group == "GPU" && it.label == label) return &it;
        return nullptr;
    };

#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
    // ---- GPU ペン層 ----
    if (BuildInfoItem* it = find("GPU ペン層（OpenGL）")) {
        if (penCpu) {
            it->value = "XYO_PEN_CPU=1 で CPU ラスタに固定";
            it->state = BuildInfoState::Warn;
        } else if (!gpu || !gpu->glProbed) {
            it->value = "未検出（設定ダイアログでプローブ）";
            it->state = BuildInfoState::Info;
        } else if (!gpu->glContextOk) {
            it->value = "GL コンテキストを作成できない" +
                        (gpu->glNote.empty() ? "" : " — " + gpu->glNote);
            it->state = BuildInfoState::Ng;
        } else if (!sdlRendererIsGl(gpu->sdlRenderer)) {
            it->value = "SDL レンダラが OpenGL ではない" +
                        (gpu->sdlRenderer.empty()
                             ? ""
                             : "（" + gpu->sdlRenderer + "）— CPU ラスタ");
            it->state = BuildInfoState::Ng;
        } else {
            it->value = "利用可 — GL " + glVersionString(gpu->glMajor,
                                                         gpu->glMinor);
            if (!gpu->glRenderer.empty())
                it->value += " / " + gpu->glRenderer;
            if (glRendererIsSoftware(gpu->glRenderer)) {
                it->value += "（ソフトウェア GL・低速）";
                it->state = BuildInfoState::Warn;
            } else {
                it->state = BuildInfoState::Ok;
            }
        }
    }

    // ---- GPU エフェクト ----
    if (BuildInfoItem* it = find("GPU エフェクト（GL 3.3+）")) {
        if (fxCpu) {
            it->value = "XYO_FX_CPU=1 で CPU パスに固定";
            it->state = BuildInfoState::Warn;
        } else if (!gpu || !gpu->glProbed) {
            it->value = "未検出（設定ダイアログでプローブ）";
            it->state = BuildInfoState::Info;
        } else if (!gpu->glContextOk || !sdlRendererIsGl(gpu->sdlRenderer)) {
            it->value = "OpenGL レンダラが必要";
            it->state = BuildInfoState::Ng;
        } else if (gpu->glMajor < 3 || (gpu->glMajor == 3 && gpu->glMinor < 3)) {
            it->value = "GL " + glVersionString(gpu->glMajor, gpu->glMinor) +
                        " < 3.3";
            it->state = BuildInfoState::Ng;
        } else {
            it->value = "利用可 — GL " + glVersionString(gpu->glMajor,
                                                         gpu->glMinor);
            it->state = glRendererIsSoftware(gpu->glRenderer)
                            ? BuildInfoState::Warn
                            : BuildInfoState::Ok;
        }
    }

    // ---- FSR ペン ----
    if (BuildInfoItem* it = find("FSR ペン高画質化")) {
        const bool enabled = envFlag1("XYO_PEN_FSR");
        if (!gpu || !gpu->glProbed) {
            it->value = enabled
                ? "XYO_PEN_FSR=1 — 実行時プローブ待ち"
                : "対応 — XYO_PEN_FSR=1 で有効化（既定 OFF）";
            it->state = BuildInfoState::Info;
        } else if (!gpu->glContextOk || !sdlRendererIsGl(gpu->sdlRenderer)) {
            it->value = "OpenGL レンダラが必要";
            it->state = BuildInfoState::Ng;
        } else if (gpu->glMajor < 4 || (gpu->glMajor == 4 && gpu->glMinor < 2)) {
            it->value = "GL " + glVersionString(gpu->glMajor, gpu->glMinor) +
                        " < 4.2（textureGather 必須）";
            it->state = BuildInfoState::Ng;
        } else if (glRendererIsSoftware(gpu->glRenderer) &&
                   !envPresent("XYO_PEN_FSR_ALLOW_SOFTWARE")) {
            it->value = "ソフトウェア GL では無効（低速のため fail-closed）";
            it->state = BuildInfoState::Ng;
        } else {
            it->value = std::string("対応 — GL ") +
                        glVersionString(gpu->glMajor, gpu->glMinor) +
                        (enabled ? "・有効化中" : "・XYO_PEN_FSR=1 で有効化");
            it->state = enabled ? BuildInfoState::Ok : BuildInfoState::Warn;
        }
    }
#endif // XYO_PEN_GL && XYO_HAVE_SDL2

    // ---- GPU 並列ループ（GL compute）----
    if (BuildInfoItem* it = find("GPU 並列ループ（GL）")) {
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
        if (gpuDisabled) {
            it->value = "XYO_GPU=0 で無効化中";
            it->state = BuildInfoState::Warn;
        } else if (penCpu) {
            it->value = "XYO_PEN_CPU=1 — GPU 経路ごと無効";
            it->state = BuildInfoState::Warn;
        } else if (!gpu || !gpu->glProbed) {
            it->value = "未検出（設定ダイアログでプローブ）";
            it->state = BuildInfoState::Info;
        } else if (!gpu->glContextOk || !sdlRendererIsGl(gpu->sdlRenderer)) {
            it->value = "OpenGL レンダラが必要";
            it->state = BuildInfoState::Ng;
        } else if (gpu->glMajor < 4 || (gpu->glMajor == 4 && gpu->glMinor < 3)) {
            it->value = "GL " + glVersionString(gpu->glMajor, gpu->glMinor) +
                        " < 4.3（compute shader 必須）";
            it->state = BuildInfoState::Ng;
        } else if (glRendererIsSoftware(gpu->glRenderer) && !gpuForce) {
            it->value = "ソフトウェア GL（" + gpu->glRenderer +
                        "）— CPU JIT の方が速いため自動で CPU へ";
            it->state = BuildInfoState::Ng;
        } else {
            it->value = "利用可 — GL " + glVersionString(gpu->glMajor,
                                                         gpu->glMinor) +
                        " / " + gpu->glRenderer;
            it->state = BuildInfoState::Ok;
        }
#else
        it->value = "未コンパイル（OpenGL compute 無し）";
        it->state = BuildInfoState::Ng;
#endif
    }

    // ---- GPU 並列ループ（Vulkan）----
    if (BuildInfoItem* it = find("GPU 並列ループ（Vulkan）")) {
#if defined(XYO_GPU_VULKAN)
        if (gpuDisabled || envZero("XYO_GPU_VK")) {
            it->value = envZero("XYO_GPU_VK") ? "XYO_GPU_VK=0 で無効化中"
                                              : "XYO_GPU=0 で無効化中";
            it->state = BuildInfoState::Warn;
        } else if (!gpu || !gpu->vkProbed) {
            it->value = "未検出（設定ダイアログでプローブ）";
            it->state = BuildInfoState::Info;
        } else if (!gpu->vulkanOk) {
            it->value = "Vulkan compute デバイス無し（CPU/llvmpipe のみ等）";
            it->state = BuildInfoState::Ng;
        } else {
            it->value = "利用可 — headless run で有効（shaderFloat64 対応 GPU）";
            it->state = BuildInfoState::Ok;
        }
#else
        it->value = "未コンパイル（glslc/Vulkan ヘッダ無し）";
        it->state = BuildInfoState::Ng;
#endif
    }

    // ---- GPU リアルタイム ----
    if (BuildInfoItem* it = find("GPU リアルタイム（ray/path）")) {
#if defined(XYO_PEN_GL) && defined(XYO_HAVE_SDL2)
        // gpuExecNative は GL compute 経路のみ（Vulkan には無い）。
        if (gpuDisabled) {
            it->value = "XYO_GPU=0 で無効化中";
            it->state = BuildInfoState::Warn;
        } else if (!gpu || !gpu->glProbed) {
            it->value = "未検出（設定ダイアログでプローブ）";
            it->state = BuildInfoState::Info;
        } else if (!gpu->glContextOk || !sdlRendererIsGl(gpu->sdlRenderer) ||
                   gpu->glMajor < 4 ||
                   (gpu->glMajor == 4 && gpu->glMinor < 3)) {
            it->value = "GL 4.3 + OpenGL レンダラが必要";
            it->state = BuildInfoState::Ng;
        } else if (glRendererIsSoftware(gpu->glRenderer) && !gpuForce) {
            it->value = "ソフトウェア GL — CPU フォールバック";
            it->state = BuildInfoState::Ng;
        } else {
            it->value = "利用可 — play --gpu-realtime ray|path";
            it->state = BuildInfoState::Ok;
        }
#else
        it->value = "未コンパイル";
        it->state = BuildInfoState::Ng;
#endif
    }
}

} // namespace

std::vector<BuildInfoItem> collectBuildInfo(const GpuRuntimeInfo* gpu) {
    std::vector<BuildInfoItem> out;
    collectStatic(out);
    resolveGpuItems(out, gpu);
    return out;
}

void probeVulkanGpu(GpuRuntimeInfo& out) {
    out.vkProbed = true;
#if defined(XYO_GPU_VULKAN)
    out.vulkanCompiled = true;
    out.vulkanOk = gpu::vulkanExecSupported();
#else
    out.vulkanCompiled = false;
#endif
}

void probeGlGpu(GpuRuntimeInfo& out) {
    out.glProbed = true;
#if defined(XYO_HAVE_SDL2) && defined(XYO_PEN_GL)
    SDL_SetMainReady();
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        out.glNote = SDL_GetError();
        return;
    }
    SDL_Window* win = SDL_CreateWindow(
        "xyo", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 64, 64,
        SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
    if (!win) {
        out.glNote = SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return;
    }

    // `xyo play` が選ぶはずのアクセラレーテッドレンダラを先に作り、
    // OpenGL 系かどうかを記録する（initGlPen と同じ判定材料）。
    SDL_Renderer* ren =
        SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (ren) {
        SDL_RendererInfo ri{};
        if (SDL_GetRendererInfo(ren, &ri) == 0 && ri.name)
            out.sdlRenderer = ri.name;
    }

    // initGlPen と同じ順で GL コンテキストを試す:
    // Linux/他は 4.3 core → 3.3 core → デフォルト、macOS は 4.1 → 3.2 core。
    static const struct { int major, minor, profile; } kTries[] = {
#if defined(__APPLE__)
        {4, 1, SDL_GL_CONTEXT_PROFILE_CORE},
        {3, 2, SDL_GL_CONTEXT_PROFILE_CORE},
        {0, 0, 0},
#else
        {4, 3, SDL_GL_CONTEXT_PROFILE_CORE},
        {3, 3, SDL_GL_CONTEXT_PROFILE_CORE},
        {0, 0, 0},
#endif
    };
    SDL_GLContext ctx = nullptr;
    for (const auto& t : kTries) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, t.major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, t.minor);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, t.profile);
        ctx = SDL_GL_CreateContext(win);
        if (ctx) break;
    }
    SDL_GL_ResetAttributes();
    if (ctx && SDL_GL_MakeCurrent(win, ctx) == 0) {
        out.glContextOk = true;
        if (const char* r = reinterpret_cast<const char*>(
                glGetString(GL_RENDERER)))
            out.glRenderer = r;
        // GL 3.0+ は整数で取れる。それ未満は GL_VERSION 文字列を解析。
        GLint maj = 0, mnr = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &maj);
        glGetIntegerv(GL_MINOR_VERSION, &mnr);
        if (maj > 0) {
            out.glMajor = int(maj);
            out.glMinor = int(mnr);
        } else if (const char* v = reinterpret_cast<const char*>(
                       glGetString(GL_VERSION))) {
            // "4.6.0 NVIDIA ..." / "OpenGL ES 3.2 ..." / "1.4 ..."
            const char* p = std::strstr(v, "ES ");
            p = p ? p + 3 : v;
            int a = 0, b = 0;
            if (std::sscanf(p, "%d.%d", &a, &b) == 2) {
                out.glMajor = a;
                out.glMinor = b;
            }
        }
    } else if (ctx) {
        out.glNote = "SDL_GL_MakeCurrent failed";
    } else {
        out.glNote = "SDL_GL_CreateContext failed";
    }
    if (ctx) {
        SDL_GL_MakeCurrent(win, nullptr);
        SDL_GL_DeleteContext(ctx);
    }
    if (ren) SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
#else
    out.glNote = "このビルドでは GL ペン無効";
#endif
}

} // namespace xyo
