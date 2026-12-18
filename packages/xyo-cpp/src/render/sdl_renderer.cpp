// xyo-cpp: SDL2 ベースの表示レンダラ。
// 座標系:
//   scratch 座標: 中心原点・y 上向き（-240..240, -180..180）
//   stage 座標:   左上原点の論理 px（0..stageW_, 0..stageH_）
//   window 座標:  SDL クライアント px（stageRect_ 内にレターボックス表示）
//   pen 座標:     stage 座標を penScale_ 倍した CPU ビットマップ

// NVIDIA DLSS Vulkan/GL interop adds GL headers to sdl_renderer.hpp.
// Declare GL prototypes before those headers are first included.
#if defined(XYO_PEN_GL)
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#endif
#endif
#include "sdl_renderer.hpp"
#include "gl_effects.hpp"
#include "dlss_alpha_coverage.hpp"

#if defined(XYO_HAVE_SDL2)

#include <SDL.h>
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
// The Web player pre-rasterizes SVGs before main() with the browser's native
// SVG engine (including text/tspan/fonts). Both display AND CPU consumers
// read these same straight RGBA pixels. No asynchronous work occurs in AOT.
EM_JS(int, xyo_web_svg_info, (const char* name, double* info), {
    var all = Module['xyoSvgBitmaps'];
    var bitmap = all && all[UTF8ToString(name)];
    if (!bitmap) return 0;
    if (bitmap.failed) return -1;
    var p = info >> 3;
    HEAPF64[p] = bitmap.width;
    HEAPF64[p + 1] = bitmap.height;
    HEAPF64[p + 2] = bitmap.scale;
    HEAPF64[p + 3] = bitmap.viewBoxX;
    HEAPF64[p + 4] = bitmap.viewBoxY;
    HEAPF64[p + 5] = bitmap.logicalWidth;
    HEAPF64[p + 6] = bitmap.logicalHeight;
    return 1;
});
EM_JS(int, xyo_web_svg_copy, (const char* name, uint8_t* pixels, int length), {
    var all = Module['xyoSvgBitmaps'];
    var bitmap = all && all[UTF8ToString(name)];
    if (!bitmap || bitmap.failed || !bitmap.pixels || bitmap.pixels.length !== length) return 0;
    HEAPU8.set(bitmap.pixels, pixels);
    return 1;
});
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unordered_map>

// M_PI は ISO C++ 標準ではない（mingw の <cmath> では未定義）
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifdef XYO_HAVE_RSVG
#include <librsvg/rsvg.h>
#else
// librsvg が無いビルド（Windows 等）の SVG フォールバック。
// 実体（*_IMPLEMENTATION）は src/render/stb_impl.cpp にある。
#include "../../third_party/nanosvgrast.h"
#endif

#if defined(XYO_PEN_GL)
#define GL_GLEXT_PROTOTYPES
#if defined(__APPLE__)
#include <OpenGL/gl3.h>
#else
#include <GL/gl.h>
#include <GL/glext.h>
#endif
#endif
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
#include "dlss_gl_pipeline.hpp"
#endif

#include "../../third_party/stb_image.h"
#include "../core/cast.hpp"
#include "../core/fileio.hpp"
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2) && defined(XYO_PEN_GL)
#include "gl_async_ppm_capture.hpp"
#endif
#include "../core/jsnum.hpp"
#include "../core/slist.hpp"
#include "../core/sstr.hpp"
#include "../gpu/gpu_isa.hpp"
#include "../gpu/gpu_analysis.hpp"
#include "../gpu/gpu_native.hpp"
#include "../model/target.hpp"
#include "effects.hpp"
#include "text.hpp"

namespace xyo {

#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2) && defined(XYO_PEN_GL)
void render::GlAsyncPpmCaptureDeleter::operator()(
        render::GlAsyncPpmCapture* capture) const noexcept {
    delete capture;
}
#endif

// ================================================ DLSS-equivalent options ====
// `XYO_RENDER_SCALE` selects the internal stage resolution. Values outside
// [0.25, 1.0] are clamped; 1.0 keeps the byte-exact legacy path.
namespace {

struct RenderScaleOptions {
    double scale = 1.0;
    double sharpness = 0.35;
    bool temporal = true;
};

RenderScaleOptions renderScaleOptionsFromEnv() {
    RenderScaleOptions o;
    if (const char* v = std::getenv("XYO_RENDER_SCALE"); v && *v) {
        char* end = nullptr;
        const double d = std::strtod(v, &end);
        if (end != v && std::isfinite(d))
            o.scale = std::clamp(d, 0.25, 1.0);
    }
    if (const char* v = std::getenv("XYO_DLSS_SHARP"); v && *v) {
        char* end = nullptr;
        const double d = std::strtod(v, &end);
        if (end != v && std::isfinite(d))
            o.sharpness = std::clamp(d, 0.0, 1.5);
    }
    if (const char* v = std::getenv("XYO_DLSS_TEMPORAL"))
        o.temporal = v[0] != '0';
    return o;
}

} // namespace

// ===================================================== ペン層プロファイル ====
// XYO_PENPROF=1 でストローク/フラッシュ/readback/変換/upload/present の
// 内訳を終了時に stderr へ出す。計測は単一スレッド前提の素朴な累算。
namespace {

struct PenProf {
    bool on = false;
    // 回数
    uint64_t strokes = 0;      // penStroke 呼び出し
    uint64_t stamps = 0;       // penStamp 呼び出し
    uint64_t gpuStamps = 0;    // 直接FBO合成されたスタンプ
    uint64_t rasterPx = 0;     // CPU ラスタが触れた画素
    uint64_t quads = 0;        // GPU バッチへ積んだストローク
    uint64_t flushes = 0;      // FBO への glDrawElements 回数
    uint64_t readbacks = 0;    // FBO → CPU 転送回数
    uint64_t convPx = 0;       // premult→straight 変換画素
    uint64_t uploads = 0;      // SDL_UpdateTexture 回数
    uint64_t frames = 0;       // draw() 回数
    uint64_t records = 0;      // GPU レコード描画のレコード数
    uint64_t rcFlushes = 0, fwdFlushes = 0;
    // 時間 (ms)
    double strokeMs = 0;       // penStroke 全体
    double stampMs = 0;        // penStamp 全体
    double rasterMs = 0;       // CPU ラスタ（penGpu()==false 経路）
    double quadMs = 0;         // quad 生成
    double flushMs = 0;        // GPU バッチ描画
    double readbackMs = 0;     // glReadPixels + 行反転
    double convertMs = 0;      // premult→straight
    double uploadMs = 0;       // SDL_UpdateTexture
    double copyMs = 0;         // SDL_RenderCopy（ペン層）
    double drawMs = 0;         // draw() 全体
    double presentMs = 0;      // SDL_RenderPresent
};

PenProf g_penProf;
struct PenProfDump {
    ~PenProfDump() {
        if (!g_penProf.on) return;
        const PenProf& p = g_penProf;
        std::fprintf(stderr,
            "PENPROF strokes=%llu rasterPx=%llu quads=%llu flushes=%llu "
            "readbacks=%llu convPx=%llu uploads=%llu frames=%llu "
            "records=%llu stamps=%llu gpuStamps=%llu\n",
            (unsigned long long)p.strokes, (unsigned long long)p.rasterPx,
            (unsigned long long)p.quads, (unsigned long long)p.flushes,
            (unsigned long long)p.readbacks,
            (unsigned long long)p.convPx, (unsigned long long)p.uploads,
            (unsigned long long)p.frames, (unsigned long long)p.records,
            (unsigned long long)p.stamps,
            (unsigned long long)p.gpuStamps);
        std::fprintf(stderr,
            "PENPROF ms stroke=%.1f raster=%.1f quad=%.1f flush=%.1f "
            "readback=%.1f convert=%.1f upload=%.1f copy=%.1f draw=%.1f "
            "present=%.1f stamp=%.1f\n",
            p.strokeMs, p.rasterMs, p.quadMs, p.flushMs, p.readbackMs,
            p.convertMs, p.uploadMs, p.copyMs, p.drawMs, p.presentMs,
            p.stampMs);
    }
} g_penProfDump;

bool penProfInit() {
    g_penProf.on = std::getenv("XYO_PENPROF") != nullptr;
    return g_penProf.on;
}
const bool g_penProfOn = penProfInit();

struct PenTimer {
    bool on;
    double* acc;
    std::chrono::steady_clock::time_point t0;
    PenTimer(double* a, bool always = false)
        : on(always || g_penProfOn), acc(a) {
        if (on) t0 = std::chrono::steady_clock::now();
    }
    ~PenTimer() {
        if (!on) return;
        *acc += std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
    }
};

// A wall-clock timer that is strictly opt-in. No clock reads or heap
// allocations occur on the normal renderer path.
struct RenderProfileTimer {
    using Clock = std::chrono::steady_clock;
    bool active = false;
    double* destination = nullptr;
    double* additional = nullptr;
    Clock::time_point start{};
    RenderProfileTimer(bool enabled, double& sum, double* second = nullptr)
        : active(enabled), destination(&sum), additional(second) {
        if (active) start = Clock::now();
    }
    ~RenderProfileTimer() {
        if (active) {
            const double elapsed = std::chrono::duration<double, std::milli>(
                Clock::now() - start).count();
            *destination += elapsed;
            if (additional) *additional += elapsed;
        }
    }
};

} // namespace

// ペン経路の環境変数フラグ。関数ローカル static だと呼び出しごとに
// スレッド安全な初期化ガード（guard 変数のロード＋分岐）が入るため、
// ファイルスコープで起動時に 1 度だけ評価する。
const bool g_penLog = std::getenv("XYO_PENLOG") != nullptr;
const bool g_penSkip = std::getenv("XYO_PENSKIP") != nullptr;
FILE* g_penTrace = []() -> FILE* {
    const char* p = std::getenv("XYO_PENTRACE");
    return p ? std::fopen(p, "wb") : nullptr;
}();
// Fold diagnostic selection once, rather than testing four flags per point.
// XYO_PEN_POINT_GENERIC=1 is an exact-path A/B switch (not a quality toggle).
const bool g_penPointGeneric = g_penProfOn || g_penLog || g_penTrace ||
    g_penSkip || std::getenv("XYO_PEN_POINT_GENERIC") != nullptr;

/// これだけ即時ラスタしたら遅延バッチへ切り替える（順序は保たれる）。
/// これだけ即時ラスタしたら遅延バッチへ切り替える（順序は保たれる）。
constexpr uint32_t kPenBatchStart = 256;
/// オーバードロー推定用の被覆タイル（px）。粗いほど安い。
constexpr int kPenTile = 64;
constexpr int kPenTileX = 8;   // penW_ <= 8*64

/// 0..255 への丸め。`std::lround` は -O2 でも PLT 呼び出しになるため、
/// ホットループでは等価な inline 版を使う（v>=0 では trunc(v+0.5) が
/// round-half-away-from-zero と一致する）。
static inline uint8_t penTo255(double v) {
    if (!(v > 0.0)) return 0;
    if (v >= 255.0) return 255;
    return static_cast<uint8_t>(static_cast<long>(v + 0.5));
}

/// 統計のスナップショット（XYO_PENPROF が無効でも常時集計する）。
PenStats penStats() {
    const PenProf& p = g_penProf;
    PenStats s;
    s.strokes = p.strokes;     s.rasterPx = p.rasterPx;
    s.quads = p.quads;         s.flushes = p.flushes;
    s.readbacks = p.readbacks; s.convPx = p.convPx;
    s.uploads = p.uploads;     s.frames = p.frames;
    s.records = p.records;
    s.rcFlushes = p.rcFlushes; s.fwdFlushes = p.fwdFlushes;
    s.strokeMs = p.strokeMs;   s.rasterMs = p.rasterMs;
    s.quadMs = p.quadMs;       s.flushMs = p.flushMs;
    s.readbackMs = p.readbackMs; s.convertMs = p.convertMs;
    s.uploadMs = p.uploadMs;   s.copyMs = p.copyMs;
    s.drawMs = p.drawMs;       s.presentMs = p.presentMs;
    return s;
}

void penStatsReset() {
    const bool on = g_penProf.on;
    g_penProf = PenProf{};
    g_penProf.on = on;
}

#if defined(XYO_PEN_GL)
// GPU ペン層の状態（実体はこの TU 内のみ）。定義はメソッド実装と
// 同じ場所ではなく不完全型のままデストラクタ等で使えないため
// ここで定義する。
struct SdlRenderer::GlPen {
    SDL_GLContext ctx = nullptr;
    GLuint fbo = 0, tex = 0, prog = 0, vao = 0, vbo = 0, ebo = 0;
    GLint uSize = -1;
    // 手動バッファ（vector::resize の二重初期化を避ける）
    float* v = nullptr;
    size_t vLen = 0, vCap = 0;
    uint32_t* ix = nullptr;
    size_t ixLen = 0, ixCap = 0;
    std::vector<uint8_t> readback;   // 反転読み戻し用（確保は初回のみ）
    bool ok = false;
    bool fboDirty = false;   // FBO が penPx_ より新しい（readback 必要）
    bool shared = false;
    bool sdlTexDirty = false;
    // SDL テクスチャ直接描画（interop）: penTex_ の GL テクスチャを
    // ペン FBO のカラーアタッチメントにして readback/convert/upload を
    // 丸ごと省く。SDL コンテキストと共有できたときだけ有効。
    bool interop = false;
    GLuint upTex = 0;        // penTex_ の GL テクスチャ名（SDL 管理）
    GLuint upFbo = 0, upVao = 0;
    GLuint upProg2d = 0, upProgRect = 0;
    // ---- per-stroke レコード展開（GL3.3 core）----
    // 1 ストローク = 10 float のインスタンス属性。6 頂点は VS が
    // gl_VertexID から生成する。per-vertex クアッド（40 float + 6 index）
    // に比べ CPU 側の書き込みと転送量が ~2.5x 少ない。
    bool useRecords = false;
    GLuint recProg = 0, recVbo = 0, recVao = 0;
    GLint recUSize = -1, recUHalf = -1, recUScale = -1;
    GLint recUJitter = -1;
    GLuint replayPreciseProg = 0;
    GLuint replayQuantizedProg = 0, replayQuantizedSsbo = 0;
    GLuint replayQuantizedTilesSsbo = 0;
    GLint replayQuantizedUTiled = -1, replayQuantizedUTileCols = -1;
    GLint replayQuantizedUSize = -1, replayQuantizedUStage = -1;
    GLint replayQuantizedUJitter = -1, replayQuantizedUCount = -1;
    GLint replayPreciseUSize = -1, replayPreciseUHalf = -1;
    GLint replayPreciseUScale = -1, replayPreciseUJitter = -1;
    GLuint replayFbo = 0;
    GLuint stampProg = 0, stampVao = 0;
    GLint stampCanvas = -1, stampCenter = -1, stampPivot = -1;
    GLint stampSize = -1, stampRotation = -1, stampScale = -1;
    GLint stampFlip = -1, stampSampler = -1;
    GLint stampFxA = -1, stampFxB = -1;
    float* rec = nullptr;
    size_t recLen = 0, recCap = 0;   // recLen は float 数
    size_t recStrokes = 0;
    ~GlPen() { std::free(v); std::free(ix); std::free(rec); }
};

/// GPU 並列スクリプト実行の状態（GL4.3 compute）。
/// VM compute shader が反復=レーンでバイトコードを解釈して
/// ストロークレコードを SSBO へ出力 → record-draw プログラムが
/// VS でレコードをクアッド展開し既存ペン FBO へ描画する。
#if !defined(__APPLE__)
struct SdlRenderer::GlCompute {
    GLuint cs = 0;        // VM compute プログラム
    GLuint rp = 0;        // レコード描画プログラム（VS 430 + FS）
    GLuint ordCs = 0;     // レーン major 記録 → 逐次順 draw-id stream
    GLuint vao = 0;       // 描画用（core profile で必須）
    GLuint paramsB = 0, globalsB = 0, codeB = 0, constsB = 0, listsB = 0;
    GLuint privB = 0, poutB = 0;
    GLuint recsB = 0, cntsB = 0, loutB = 0;
    GLuint idsB = 0, offsB = 0;   // draw-id stream / レーン別オフセット
    GLuint txnTex = 0, txnFbo = 0; // private pen transaction for chunked VM
    int txnW = 0, txnH = 0;
    GLint uSize = -1, uHalf = -1, uScale = -1, uMax = -1, uOrd = -1;
    GLint ordULanes = -1;
    size_t recCap = 0, cntCap = 0, loutCap = 0, idsCap = 0,
           offsCap = 0;
    GLint64 ssboMax = 0;          // GL_MAX_SHADER_STORAGE_BLOCK_SIZE
    GLint maxGroupsX = 0;         // GL_MAX_COMPUTE_WORK_GROUP_COUNT[0]
    std::vector<uint32_t> cntReadback;
    std::vector<uint32_t> ordOffsets;
    std::vector<double> listsCache;   // 前回 listsB にアップロードした内容
    bool listsCacheValid = false;
    struct NativeProgs {
        GLuint fast = 0, capture = 0;
        GLint uBaseFast = -1, uDispFast = -1;
        GLint uBaseCap = -1, uDispCap = -1;
        GLint uMetaFast = -1, uMetaCap = -1;
        GLint uColsFast = -1, uTotalFast = -1, uSeedFast = -1;
        GLint uColsCap = -1, uTotalCap = -1, uSeedCap = -1;
    };
    std::unordered_map<std::string, NativeProgs> nprogs;
    std::deque<std::string> nprogOrder;
    GLuint detCs = 0, rowCs = 0;
    GLint detUTotal = -1, detUColOff = -1, detULast = -1;
    GLint rowUCols = -1, rowURows = -1, rowUCap = -1, rowUColOff = -1,
          rowUStepX = -1, rowUStepY = -1,
          rowUBrush = -1, rowUFence = -1, rowULast = -1;
    GLuint nParamsB = 0, nMetaB = 0, nObB = 0, nLeB = 0, nAiB = 0,
           nAoB = 0;
    size_t nParamCap = 0, nMetaCap = 0, nObCap = 0, nLeCap = 0,
           nAiCap = 0, nAoCap = 0;
    uint64_t nScene = ~0ull;
    const void* nSceneProg = nullptr;
    std::vector<float> nScalar;
    std::vector<float> nAccum;
    bool nAccumValid = false;
    GLuint timQ[4] = {0, 0, 0, 0};
    uint32_t timCount = 0;
    bool ok = false;
};
#else
struct SdlRenderer::GlCompute {};
#endif
#else
struct SdlRenderer::GlPen {};
struct SdlRenderer::GlCompute {};
#endif

namespace {

// Standard Scratch always renders its pen to the logical stage resolution.
// TurboWarp High Quality Pen instead uses the displayed stage's pixel size.
constexpr double kPenScale = 1.0;

uint8_t clampByte(double v) {
    return static_cast<uint8_t>(std::clamp(v, 0.0, 255.0));
}

// ---- UI 描画ヘルパ（走査線方式の図形塗り）-------------------------------

void fillDisc(SDL_Renderer* r, int cx, int cy, int rad) {
    for (int dy = -rad + 1; dy < rad; ++dy) {
        int dx = static_cast<int>(
            std::sqrt(static_cast<double>(rad) * rad - dy * dy));
        SDL_RenderDrawLine(r, cx - dx + 1, cy + dy, cx + dx - 1, cy + dy);
    }
}

void fillDisc(SDL_Renderer* r, int cx, int cy, int rad,
              uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    fillDisc(r, cx, cy, rad);
}

void fillRoundedRect(SDL_Renderer* r, const SDL_Rect& rc, int rad) {
    if (rad <= 0 || rc.w < 2 * rad || rc.h < 2 * rad || rc.w <= 0 ||
        rc.h <= 0) {
        SDL_RenderFillRect(r, &rc);
        return;
    }
    SDL_Rect mid{rc.x, rc.y + rad, rc.w, rc.h - 2 * rad};
    SDL_RenderFillRect(r, &mid);
    SDL_Rect top{rc.x + rad, rc.y, rc.w - 2 * rad, rad};
    SDL_RenderFillRect(r, &top);
    SDL_Rect bot{rc.x + rad, rc.y + rc.h - rad, rc.w - 2 * rad, rad};
    SDL_RenderFillRect(r, &bot);
    fillDisc(r, rc.x + rad, rc.y + rad, rad);
    fillDisc(r, rc.x + rc.w - rad, rc.y + rad, rad);
    fillDisc(r, rc.x + rad, rc.y + rc.h - rad, rad);
    fillDisc(r, rc.x + rc.w - rad, rc.y + rc.h - rad, rad);
}

void fillRoundedRect(SDL_Renderer* r, const SDL_Rect& rc, int rad,
                     uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    fillRoundedRect(r, rc, rad);
}

/// 1px 枠付き角丸ボックス（外側を枠色で一回り大きく塗る方式）
void roundedBox(SDL_Renderer* r, SDL_Rect rc, int rad,
                uint8_t fr, uint8_t fg, uint8_t fb, uint8_t fa,
                uint8_t br, uint8_t bg, uint8_t bb, uint8_t ba) {
    SDL_Rect outer{rc.x - 1, rc.y - 1, rc.w + 2, rc.h + 2};
    fillRoundedRect(r, outer, rad + 1, br, bg, bb, ba);
    fillRoundedRect(r, rc, rad, fr, fg, fb, fa);
}

/// 正八角形（ストップサイン用）: 半幅 r、隅を 45° でカット
void fillOctagon(SDL_Renderer* r, int cx, int cy, int rad) {
    for (int dy = -rad + 1; dy < rad; ++dy) {
        int hw = static_cast<int>(rad * 1.4142) - std::abs(dy);
        hw = std::min(hw, rad);
        SDL_RenderDrawLine(r, cx - hw + 1, cy + dy, cx + hw - 1, cy + dy);
    }
}

} // namespace

// ============================================================ 初期化 ====

void SdlRenderer::setHighQualityPen(bool enabled) {
    if (highQualityPen_ == enabled) return;
    highQualityPen_ = enabled;
    penResizeIfNeeded();
}

void SdlRenderer::setRenderScale(double scale) {
    if (!std::isfinite(scale)) return;
    const double clamped = std::clamp(scale, 0.25, 1.0);
    if (std::abs(clamped - renderScale_) < 1e-9) return;
    renderScale_ = clamped;
    releaseStageTarget();
    if (glUpscale_) glUpscale_->reset();
    penResizeIfNeeded();
}

bool SdlRenderer::init(Runtime& rt, int scale) {
    rt_ = &rt;
    stageW_ = rt.stageWidth;
    stageH_ = rt.stageHeight;
    scale_ = std::max(1, scale);
    {
        const RenderScaleOptions rs = renderScaleOptionsFromEnv();
        renderSharpness_ = rs.sharpness;
        renderTemporal_ = rs.temporal;
        setRenderScale(rs.scale);
    }

    // "1": window mapped nowhere but still using the desktop video driver.
    // "offscreen": SDL's EGL offscreen video driver without X11/Wayland.
    // Select it before SDL initializes the video subsystem. If another
    // component already initialized a different driver, fail explicitly
    // rather than claiming to be display-server independent.
    const char* headlessFlag = std::getenv("XYO_HEADLESS");
    const bool offscreenRequested =
        headlessFlag && std::strcmp(headlessFlag, "offscreen") == 0;
    const bool hiddenWindow =
        offscreenRequested || (headlessFlag && headlessFlag[0] == '1');
    if (offscreenRequested) {
        if (SDL_WasInit(SDL_INIT_VIDEO) &&
            SDL_strcmp(SDL_GetCurrentVideoDriver(), "offscreen") != 0) {
            std::fprintf(stderr,
                "XYO_HEADLESS=offscreen requires SDL's offscreen video "
                "driver before SDL_INIT_VIDEO\n");
            return false;
        }
        if (SDL_setenv("SDL_VIDEODRIVER", "offscreen", 1) != 0) {
            std::fprintf(stderr,
                "Cannot select SDL offscreen video driver\n");
            return false;
        }
    }
    // Windows の SDL2 は SDL_MAIN_NEEDED でビルドされており、SDL_main を
    // 使わない（SDL_MAIN_HANDLED）アプリは SDL_SetMainReady() を呼ばないと
    // SDL_InitSubSystem が "Application didn't initialize properly" で失敗する。
    SDL_SetMainReady();
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return false;
    }
    // "1" uses a hidden desktop window. "offscreen" uses a hidden
    // SDL window backed by EGL, with no display server connection.
    const Uint32 windowFlags = SDL_WINDOW_RESIZABLE |
        (hiddenWindow ? SDL_WINDOW_HIDDEN : 0u);
    window_ = SDL_CreateWindow("xyo", SDL_WINDOWPOS_CENTERED,
                               SDL_WINDOWPOS_CENTERED, stageW_ * scale_,
                               stageH_ * scale_, windowFlags);
    if (!window_) {
        std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return false;
    }
#if defined(__APPLE__) && defined(XYO_PEN_GL)
    // The SDL dummy video driver used in headless CI has no OpenGL renderer.
    const char* videoDriver = SDL_GetCurrentVideoDriver();
    if (!std::getenv("XYO_PEN_CPU") && videoDriver &&
        SDL_strcmp(videoDriver, "dummy") != 0)
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
#endif
#if defined(__EMSCRIPTEN__)
    // Browser SDL presents into a single OffscreenCanvas. Choosing WebGL here
    // would permanently reserve that canvas for a GL context, while SDL's
    // software present path needs the same canvas as Canvas2D. The browser
    // port composites the authoritative pixels through WebGPU separately, so
    // keep SDL's internal raster target deterministic and reusable.
    renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
#else
    renderer_ = SDL_CreateRenderer(
        window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer_)
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
#endif
    if (!renderer_) {
        std::fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        return false;
    }
    // Native NVIDIA DLSS requires SDL's desktop OpenGL backend. Keep the
    // selected driver observable without enabling diagnostics by default.
    if (std::getenv("XYO_DLSS_REAL_DEBUG")) {
        if (hiddenWindow)
            std::fprintf(stderr,
                "[real DLSS] SDL window hidden: %s\n",
                (SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN)
                    ? "yes" : "no");
        SDL_RendererInfo debugInfo{};
        SDL_GetRendererInfo(renderer_, &debugInfo);
        std::fprintf(stderr,
            "[real DLSS] SDL video driver=%s\n",
            SDL_GetCurrentVideoDriver()
                ? SDL_GetCurrentVideoDriver() : "(unknown)");
        std::fprintf(stderr,
            "[real DLSS] SDL renderer=%s, OpenGL context=%s, stage=%dx%d, "
            "requested render scale=%.3f\n",
            debugInfo.name ? debugInfo.name : "(unknown)",
            SDL_GL_GetCurrentContext() ? "yes" : "no",
            stageW_, stageH_, renderScale_);
    }
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    recomputeViewport();
    initTargetsAndUi();
    return true;
}

/// init/initEmbedded 共通: drawable 生成・コールバック・カーソル・ask。
void SdlRenderer::initTargetsAndUi() {
    // Keep GPU memory bounded in clone-heavy projects. The cache owns only
    // display-side textures; CPU hit-testing and costume assets are separate.
    if (const char* budget = std::getenv("XYO_FX_CACHE_MB")) {
        char* end = nullptr;
        const unsigned long mb = std::strtoul(budget, &end, 10);
        if (end != budget && *end == '\0' && mb >= 1 && mb <= 4096)
            gpuEffectMaxBytes_ = size_t(mb) * 1024 * 1024;
    }
    for (Target* t : rt_->targets) {
        if (t->isStage) createDrawableForTarget(t, "backdrop");
        else if (t->isRenderable()) createDrawableForTarget(t, "sprite");
    }
    rt_->onTargetCreated = [this](Target* t) {
        if (t->isRenderable()) createDrawableForTarget(t, "sprite");
    };
    rt_->onTargetRemoved = [this](Target* t) {
        int id = drawableOfTarget(t);
        if (id >= 0) destroyDrawable(id);
    };
    // システムカーソル
    curArrow_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
    curHand_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
    curIbeam_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_IBEAM);
    curActive_ = curArrow_;
    // ask and wait — 質問表示/非表示で入力欄を開閉
    rt_->onQuestion = [this](const std::u16string* q) {
        if (std::getenv("XYO_DEBUG"))
            std::fprintf(stderr, "[onQuestion] q=%p\n", (const void*)q);
        if (q) {
            askActive_ = true;
            askQuestion_ = *q;
            askInput_.clear();
            askCaret_ = 0;
            SDL_StartTextInput();
        } else {
            askActive_ = false;
            askInput_.clear();
            askCaret_ = 0;
            SDL_StopTextInput();
        }
    };
}

/// 埋め込みモード（エディタ）: renderer を共有し、自前ウィンドウは作らない。
/// draw() は clear/present せず stageRect_ の領域にだけ描く。
bool SdlRenderer::initEmbedded(Runtime& rt, SDL_Renderer* renderer, SDL_Window* window) {
    if (!renderer || !window) return false;
    rt_ = &rt;
    stageW_ = rt.stageWidth;
    stageH_ = rt.stageHeight;
    scale_ = 1;
    {
        const RenderScaleOptions rs = renderScaleOptionsFromEnv();
        renderSharpness_ = rs.sharpness;
        renderTemporal_ = rs.temporal;
        setRenderScale(rs.scale);
    }
    embedded_ = true;
    renderer_ = renderer;
    window_ = window;
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    // stageRect_ は setStageRect でセットされるまで 0（描画しない）。
    stageRect_ = IRect{0, 0, 0, 0};
    flagRect_[0] = flagRect_[1] = flagRect_[2] = flagRect_[3] = 0;
    stopRect_[0] = stopRect_[1] = stopRect_[2] = stopRect_[3] = 0;
    initTargetsAndUi();
    return true;
}

void SdlRenderer::setStageRect(const IRect& r) {
    stageRect_ = r;
    penResizeIfNeeded();
    // 埋め込みでは緑旗/停止はエディタ側が描くので chrome は無効。
    flagRect_[0] = flagRect_[1] = flagRect_[2] = flagRect_[3] = 0;
    stopRect_[0] = stopRect_[1] = stopRect_[2] = stopRect_[3] = 0;
}

SDL_Texture* SdlRenderer::spriteTexture(Target* t, double* lw, double* lh,
                                        double* rcx, double* rcy) {
    if (!t || !renderer_) return nullptr;
    Skin* s = skinForTarget(t);
    if (!s || !s->tex) return nullptr;
    if (lw) *lw = s->logicalW;
    if (lh) *lh = s->logicalH;
    if (rcx) *rcx = s->rcx;
    if (rcy) *rcy = s->rcy;
    return s->tex;
}

SDL_Texture* SdlRenderer::costumeTexture(const Costume* c, double* lw,
                                         double* lh) {
    if (!c || !renderer_) return nullptr;
    Skin* s = decodeCostume(c);
    if (!s || !s->tex) return nullptr;
    if (lw) *lw = s->logicalW;
    if (lh) *lh = s->logicalH;
    return s->tex;
}

bool SdlRenderer::costumePixels(const Costume* c, std::vector<uint8_t>& out,
                                int* w, int* h) {
    if (!c || !renderer_) return false;
    Skin* s = decodeCostume(c);
    if (!s || s->px.empty()) return false;
    out = s->px;
    if (w) *w = s->w;
    if (h) *h = s->h;
    return true;
}

SdlRenderer::~SdlRenderer() {
    // PBO fences and mappings require an active GL context: flush before
    // destroying SDL renderer and GL/Vulkan interop resources.
    if (!flushPPMAsync())
        std::fprintf(stderr, "[async PPM] pending capture failed at shutdown\n");
    SDL_StopTextInput();
    if (rt_) {
        rt_->onQuestion = nullptr;
        rt_->onTargetCreated = nullptr;
        rt_->onTargetRemoved = nullptr;
    }
    if (curArrow_) SDL_FreeCursor(curArrow_);
    if (curHand_) SDL_FreeCursor(curHand_);
    if (curIbeam_) SDL_FreeCursor(curIbeam_);
    for (auto& [id, d] : drawables_) releaseGpuEffectTexture(d);
    gpuEffects_.reset();
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    glDlss_.reset();
    if (dlssPenReplayTex_) SDL_DestroyTexture(dlssPenReplayTex_);
    if (dlssPenReplayGpuTex_) SDL_DestroyTexture(dlssPenReplayGpuTex_);
#endif
    releaseStageTarget();
    glUpscale_.reset();
    glPenFsr_.reset();
    for (auto& [id, e] : textCache_) SDL_DestroyTexture(e.tex);
    for (auto& [c, s] : skins_) if (s) freeSkin(*s);
    if (penTex_) SDL_DestroyTexture(penTex_);
#if defined(XYO_PEN_GL)
    if (glPen_ && glPen_->ctx) {
        if (SDL_GL_MakeCurrent(window_, glPen_->ctx) == 0) {
            GlPen& g = *glPen_;
            if (g.vao) glDeleteVertexArrays(1, &g.vao);
            if (g.vbo) glDeleteBuffers(1, &g.vbo);
            if (g.ebo) glDeleteBuffers(1, &g.ebo);
            if (g.prog) glDeleteProgram(g.prog);
            if (g.recProg) glDeleteProgram(g.recProg);
            if (g.replayPreciseProg) glDeleteProgram(g.replayPreciseProg);
            if (g.replayQuantizedProg) glDeleteProgram(g.replayQuantizedProg);
            if (g.replayQuantizedSsbo) glDeleteBuffers(1, &g.replayQuantizedSsbo);
            if (g.replayQuantizedTilesSsbo) glDeleteBuffers(1, &g.replayQuantizedTilesSsbo);
            if (g.replayFbo) glDeleteFramebuffers(1, &g.replayFbo);
            if (g.recVbo) glDeleteBuffers(1, &g.recVbo);
            if (g.recVao) glDeleteVertexArrays(1, &g.recVao);
            if (g.stampProg) glDeleteProgram(g.stampProg);
            if (g.stampVao) glDeleteVertexArrays(1, &g.stampVao);
            if (g.fbo) glDeleteFramebuffers(1, &g.fbo);
            if (g.tex) glDeleteTextures(1, &g.tex);
#if !defined(__APPLE__)
            if (glComp_) {
                GlCompute& c = *glComp_;
                if (c.cs) glDeleteProgram(c.cs);
                if (c.rp) glDeleteProgram(c.rp);
                if (c.vao) glDeleteVertexArrays(1, &c.vao);
                for (auto& [k, p] : c.nprogs) {
                    if (p.fast) glDeleteProgram(p.fast);
                    if (p.capture) glDeleteProgram(p.capture);
                }
                c.nprogs.clear();
                if (c.detCs) glDeleteProgram(c.detCs);
                if (c.rowCs) glDeleteProgram(c.rowCs);
                if (c.ordCs) glDeleteProgram(c.ordCs);
                if (c.txnFbo) glDeleteFramebuffers(1, &c.txnFbo);
                if (c.txnTex) glDeleteTextures(1, &c.txnTex);
                GLuint bs[] = {c.paramsB, c.globalsB, c.codeB, c.constsB,
                               c.listsB, c.privB, c.poutB,
                               c.recsB, c.cntsB, c.loutB,
                               c.idsB, c.offsB,
                               c.nParamsB, c.nMetaB, c.nObB,
                               c.nLeB, c.nAiB, c.nAoB};
                glDeleteBuffers(18, bs);
                if (c.timQ[0]) glDeleteQueries(4, c.timQ);
            }
#endif
            if (g.upFbo) glDeleteFramebuffers(1, &g.upFbo);
            if (g.upVao) glDeleteVertexArrays(1, &g.upVao);
            if (g.upProg2d) glDeleteProgram(g.upProg2d);
            if (g.upProgRect) glDeleteProgram(g.upProgRect);
            if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        }
        SDL_GL_DeleteContext(glPen_->ctx);
    }
    delete glPen_;
    glPen_ = nullptr;
    delete glComp_;
    glComp_ = nullptr;
#endif
    if (!embedded_) {
        if (renderer_) SDL_DestroyRenderer(renderer_);
        if (window_) SDL_DestroyWindow(window_);
#if !defined(__EMSCRIPTEN__)
        // Keep browser SDL's video subsystem initialized across project
        // reloads. Quitting it can invalidate the single transferred
        // OffscreenCanvas context that the next runtime must reuse.
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
#endif
    }
    renderer_ = nullptr;
    window_ = nullptr;
}

void SdlRenderer::recomputeViewport() {
    if (!window_) return;
    int w = 0, h = 0;
    SDL_GetWindowSize(window_, &w, &h);
    double s = std::min(w / double(stageW_), h / double(stageH_));
    stageRect_.w = static_cast<int>(stageW_ * s);
    stageRect_.h = static_cast<int>(stageH_ * s);
    stageRect_.x = (w - stageRect_.w) / 2;
    stageRect_.y = (h - stageRect_.h) / 2;
    // UI ボタン（ステージ右上内側）
    int bs = static_cast<int>(22 * s);
    flagRect_[0] = stageRect_.x + stageRect_.w - 2 * bs - 12;
    flagRect_[1] = stageRect_.y + 6;
    flagRect_[2] = flagRect_[3] = bs;
    stopRect_[0] = stageRect_.x + stageRect_.w - bs - 6;
    stopRect_[1] = stageRect_.y + 6;
    stopRect_[2] = stopRect_[3] = bs;
    penResizeIfNeeded();
}

// ========================================================= drawable ====

void SdlRenderer::createDrawableForTarget(Target* t, const char* group) {
    if (t->drawableID >= 0) return;
    Drawable d;
    d.id = nextDrawableId_++;
    d.target = t;
    d.group = group;
    d.order = t->layerOrder;
    drawables_[d.id] = d;
    t->drawableID = d.id;
}

SdlRenderer::Drawable* SdlRenderer::drawableFor(int id) {
    auto it = drawables_.find(id);
    return it == drawables_.end() ? nullptr : &it->second;
}
const SdlRenderer::Drawable* SdlRenderer::drawableFor(int id) const {
    auto it = const_cast<SdlRenderer*>(this)->drawables_.find(id);
    return it == drawables_.end() ? nullptr : &it->second;
}

void SdlRenderer::freeSkin(Skin& s) {
    if (s.tex) SDL_DestroyTexture(s.tex);
    s.tex = nullptr;
    if (s.gpuStampFxTex) SDL_DestroyTexture(s.gpuStampFxTex);
    s.gpuStampFxTex = nullptr;
    for (auto& [k, v] : s.fx)
        if (v.tex) SDL_DestroyTexture(static_cast<SDL_Texture*>(v.tex));
    s.fx.clear();
}

namespace {
// Cache only large, expensive SVG rasterizations. Reuse exact RGBA pixels
// keyed by bytes+rotation center so collision masks stay platform-exact.

// Scratch の paint editor は viewBox を "0,0,W,H"（カンマ区切り）で出す。
// sscanf("%lf %lf %lf %lf") はカンマで止まり 1 値しか読めないため、
// カンマ・空白の両方を区切りとする自前パーサで読む（Windows の nanosvg
// 経路専用。librsvg 経路はライブラリが解釈する）。
inline bool parseSvgViewBox(const char* s, double& x, double& y, double& w,
                            double& h) {
    double v[4] = {0, 0, 0, 0};
    int n = 0;
    const char* p = s;
    while (n < 4) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' ||
               *p == ',')
            ++p;
        if (*p == '\0' || *p == '"' || *p == '\'') return n == 4;
        char* end = nullptr;
        v[n] = std::strtod(p, &end);
        if (end == p) return false;
        ++n;
        p = end;
    }
    x = v[0];
    y = v[1];
    w = v[2];
    h = v[3];
    return true;
}
// and geometry; SDL textures remain per-renderer/main-thread objects.
// The format version must change when rasterization semantics change.
constexpr uint64_t kSkinCacheMagic =
#ifdef XYO_HAVE_RSVG
    0x58594f534b494e75ULL; // librsvg+premultiplied-alpha correction
#else
    0x58594f534b494e77ULL; // nanosvg fallback（viewBox カンマ区切り対応版）
#endif

struct CachedSkinPixels {
    int32_t w = 0, h = 0;
    double scale = 1, rcx = 0, rcy = 0, logicalW = 0, logicalH = 0;
    std::vector<uint8_t> pixels;
};

struct SkinCacheHeader {
    uint64_t magic = kSkinCacheMagic;
    uint64_t sourceHash = 0;
    uint64_t pixelHash = 0;
    uint64_t bytes = 0;
    int32_t w = 0, h = 0;
    double scale = 1, rcx = 0, rcy = 0, logicalW = 0, logicalH = 0;
};

uint64_t hashSkinBytes(const void* bytes, size_t length,
                       uint64_t hash = 14695981039346656037ULL) {
    const auto* src = static_cast<const uint8_t*>(bytes);
    for (size_t i = 0; i < length; ++i)
        hash = (hash ^ src[i]) * 1099511628211ULL;
    return hash;
}

struct SkinCacheKey {
    std::filesystem::path path;
    uint64_t hash = 0;
};

SkinCacheKey skinCacheKey(const Costume& c) {
    const char* disabled = std::getenv("XYO_SKIN_CACHE");
    if ((disabled && disabled[0] == '0') || c.dataFormat != "svg" ||
        c.data.size() < 16384)
        return {};
    const char* root = std::getenv("XYO_SKIN_CACHE_DIR");
    std::filesystem::path dir;
    if (root && *root) dir = root;
    else if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg)
        dir = std::filesystem::path(xdg) / "xyo-cpp" / "skins";
    else if (const char* home = std::getenv("HOME"); home && *home)
        dir = std::filesystem::path(home) / ".cache" / "xyo-cpp" / "skins";
    else return {};

    uint64_t h = hashSkinBytes(c.data.data(), c.data.size());
    h = hashSkinBytes(&c.bitmapResolution, sizeof(c.bitmapResolution), h);
    h = hashSkinBytes(&c.rotationCenterX, sizeof(c.rotationCenterX), h);
    h = hashSkinBytes(&c.rotationCenterY, sizeof(c.rotationCenterY), h);
    h = hashSkinBytes(&kSkinCacheMagic, sizeof(kSkinCacheMagic), h);
#ifdef XYO_HAVE_RSVG
    // A different librsvg build may rasterize the same SVG differently.
    constexpr uint64_t rasterVersion =
        (uint64_t(LIBRSVG_MAJOR_VERSION) << 40) |
        (uint64_t(LIBRSVG_MINOR_VERSION) << 20) |
        uint64_t(LIBRSVG_MICRO_VERSION);
    h = hashSkinBytes(&rasterVersion, sizeof(rasterVersion), h);
#endif
    char filename[48];
    std::snprintf(filename, sizeof(filename), "skin-%016llx.rgba",
                  static_cast<unsigned long long>(h));
    return {dir / filename, h};
}

bool readSkinCache(const SkinCacheKey& key, CachedSkinPixels& out) {
    if (key.path.empty()) return false;
    std::ifstream f(key.path, std::ios::binary);
    if (!f) return false;
    SkinCacheHeader hdr;
    if (!f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr))) return false;
    if (hdr.magic != kSkinCacheMagic || hdr.sourceHash != key.hash ||
        hdr.w <= 0 || hdr.h <= 0 || hdr.w > 8192 || hdr.h > 8192 ||
        uint64_t(hdr.w) * uint64_t(hdr.h) > 64ULL * 1024 * 1024 ||
        hdr.bytes != uint64_t(hdr.w) * hdr.h * 4 ||
        hdr.bytes > 64ULL * 1024 * 1024 ||
        !std::isfinite(hdr.scale) || hdr.scale <= 0 ||
        !std::isfinite(hdr.rcx) || !std::isfinite(hdr.rcy) ||
        !std::isfinite(hdr.logicalW) || !std::isfinite(hdr.logicalH))
        return false;
    out.pixels.resize(static_cast<size_t>(hdr.bytes));
    if (!f.read(reinterpret_cast<char*>(out.pixels.data()), hdr.bytes) ||
        hashSkinBytes(out.pixels.data(), out.pixels.size()) != hdr.pixelHash) {
        out.pixels.clear();
        return false;
    }
    out.w = hdr.w; out.h = hdr.h;
    out.scale = hdr.scale; out.rcx = hdr.rcx; out.rcy = hdr.rcy;
    out.logicalW = hdr.logicalW; out.logicalH = hdr.logicalH;
    return true;
}

void trimSkinCache(const std::filesystem::path& dir) {
    // Bound persistent cache growth across unrelated Scratch projects.
    size_t maxMb = 512;
    if (const char* value = std::getenv("XYO_SKIN_CACHE_MB")) {
        const long n = std::strtol(value, nullptr, 10);
        if (n >= 64 && n <= 4096) maxMb = size_t(n);
    }
    const uintmax_t budget = uintmax_t(maxMb) * 1024 * 1024;
    struct Entry {
        std::filesystem::path path;
        uintmax_t bytes;
        std::filesystem::file_time_type time;
    };
    std::vector<Entry> entries;
    uintmax_t total = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end;
         !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name.size() != 26 || name.substr(0, 5) != "skin-" ||
            name.substr(name.size() - 5) != ".rgba" ||
            !it->is_regular_file(ec))
            continue;
        const uintmax_t size = it->file_size(ec);
        if (ec) break;
        const auto when = it->last_write_time(ec);
        if (ec) break;
        total += size;
        entries.push_back({it->path(), size, when});
    }
    if (ec || total <= budget) return;
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) {
                  return a.time < b.time;
              });
    for (const Entry& item : entries) {
        if (total <= budget) break;
        std::filesystem::remove(item.path, ec);
        if (!ec) total -= item.bytes;
        ec.clear();
    }
}

void writeSkinCache(const SkinCacheKey& key, const CachedSkinPixels& data) {
    // Cache writes are opportunistic: never fail a project on IO errors.
    if (key.path.empty() || data.pixels.empty() ||
        data.pixels.size() > 32ULL * 1024 * 1024)
        return;
    std::error_code ec;
    std::filesystem::create_directories(key.path.parent_path(), ec);
    if (ec) return;
    SkinCacheHeader hdr;
    hdr.sourceHash = key.hash;
    hdr.pixelHash = hashSkinBytes(data.pixels.data(), data.pixels.size());
    hdr.bytes = data.pixels.size();
    hdr.w = data.w; hdr.h = data.h;
    hdr.scale = data.scale; hdr.rcx = data.rcx; hdr.rcy = data.rcy;
    hdr.logicalW = data.logicalW; hdr.logicalH = data.logicalH;
    const auto temp = key.path.string() + ".tmp-" +
        std::to_string(std::chrono::steady_clock::now().
                       time_since_epoch().count()) + "-" +
        std::to_string(std::hash<std::thread::id>{}(
            std::this_thread::get_id()));
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr)) ||
            !f.write(reinterpret_cast<const char*>(data.pixels.data()),
                     data.pixels.size())) {
            f.close();
            std::filesystem::remove(temp, ec);
            return;
        }
    }
    std::filesystem::rename(temp, key.path, ec);
    if (ec) std::filesystem::remove(temp, ec);
    else trimSkinCache(key.path.parent_path());
}
} // namespace

SdlRenderer::Skin* SdlRenderer::decodeCostume(const Costume* c) {
    const bool traceSkin = std::getenv("XYO_SKINPROF") != nullptr;
    const auto startedSkin = traceSkin ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
    RenderProfileTimer timing(profileActive_, frameProfile_.costumeDecodeMs);
    if (profileActive_) ++frameProfile_.costumeDecodes;
    if (!c) return nullptr;
    auto fail = [this, c]() -> Skin* {
        skins_.try_emplace(c);
        return nullptr;
    };
    auto skin = std::make_unique<Skin>();
    if (c->data.empty()) return fail();
    // scratch-render は SVG の viewBox 幅・高さを「論理サイズ」とし、
    // rotationCenter から viewBox の原点を引く（LLK/scratch-render#90）。
    // ラスタライズ後の ceil された px 数を論理サイズにすると 0.3〜0.5px
    // ずれ、フェンス位置が 1px 変わる。viewBox がある場合だけ上書きする。
    double svgLogicalW = 0, svgLogicalH = 0;
    const SkinCacheKey cacheKey = skinCacheKey(*c);
    CachedSkinPixels cached;
    const bool cacheHit = readSkinCache(cacheKey, cached);
    if (cacheHit) {
        skin->w = cached.w;
        skin->h = cached.h;
        skin->scale = cached.scale;
        skin->rcx = cached.rcx;
        skin->rcy = cached.rcy;
        skin->logicalW = cached.logicalW;
        skin->logicalH = cached.logicalH;
        skin->px = std::move(cached.pixels);
    } else {
    if (c->dataFormat == "svg") {
#if defined(__EMSCRIPTEN__)
        const std::string browserName = c->md5.empty() ? c->assetId + ".svg" : c->md5;
        double info[7]{};
        const int prepared = xyo_web_svg_info(browserName.c_str(), info);
        if (prepared < 0) return fail();
        if (prepared > 0) {
            const double w=info[0], h=info[1], scale=info[2];
            if (!(std::isfinite(w)&&std::isfinite(h)&&std::isfinite(scale)&&
                  w>0&&h>0&&scale>0&&w<=8192&&h<=8192&&
                  std::floor(w)==w&&std::floor(h)==h&&w*h<=64.0*1024.0*1024.0&&
                  std::isfinite(info[3])&&std::isfinite(info[4])&&
                  std::isfinite(info[5])&&std::isfinite(info[6])&&info[5]>0&&info[6]>0)) return fail();
            skin->w=int(w);skin->h=int(h);skin->scale=scale;
            skin->px.resize(size_t(skin->w)*skin->h*4);
            if (!xyo_web_svg_copy(browserName.c_str(),skin->px.data(),int(skin->px.size()))) return fail();
            skin->rcx=c->rotationCenterX-info[3];
            skin->rcy=c->rotationCenterY-info[4];
            svgLogicalW=info[5];svgLogicalH=info[6];
        } else
#endif
        {
#ifndef XYO_HAVE_RSVG
        // librsvg の無いビルド（Windows 等）は nanosvg でラスタ化する。
        // <text>/<tspan> は描画されない（nanosvg の制約）が、Scratch の
        // コスチュームは図形が主なので空白になるよりは良い。
        std::string xml(reinterpret_cast<const char*>(c->data.data()),
                        c->data.size());
        NSVGimage* img = nsvgParse(xml.data(), "px", 96.0f);
        if (!img) return fail();
        double rs = 2.0 * std::max(1.0, c->bitmapResolution);
        double rw = double(img->width) * rs, rh = double(img->height) * rs;
        if (!(std::isfinite(rs) && rs > 0 && std::isfinite(rw) &&
              std::isfinite(rh) && rw > 0 && rh > 0) ||
            rw > 8192.0 || rh > 8192.0 ||
            rw * rh > 64.0 * 1024.0 * 1024.0) {
            nsvgDelete(img);
            return fail();
        }
        skin->w = static_cast<int>(std::ceil(rw));
        skin->h = static_cast<int>(std::ceil(rh));
        skin->scale = rs;
        skin->px.assign(static_cast<size_t>(skin->w) * skin->h * 4, 0);
        NSVGrasterizer* rast = nsvgCreateRasterizer();
        if (!rast) {
            nsvgDelete(img);
            return fail();
        }
        // nanosvgrast の出力は非乗算（straight）RGBA8 = Skin::px の約束
        nsvgRasterize(rast, img, 0, 0, static_cast<float>(rs),
                      skin->px.data(), skin->w, skin->h, skin->w * 4);
        nsvgDeleteRasterizer(rast);
        nsvgDelete(img);
        // viewBox の原点・寸法（nanosvg は原点を捨てるので XML から拾う）。
        // Scratch は "0,0,W,H" とカンマで出すため sscanf ではなく自前パーサ。
        double vbX = 0, vbY = 0, vbW = 0, vbH = 0;
        {
            size_t p = xml.find("viewBox");
            if (p != std::string::npos) {
                size_t q = xml.find_first_of("\"'", p);
                if (q != std::string::npos)
                    parseSvgViewBox(xml.c_str() + q + 1, vbX, vbY, vbW, vbH);
            }
        }
        // SVG の rotationCenter は論理 px（= svg px）
        skin->rcx = c->rotationCenterX - vbX;
        skin->rcy = c->rotationCenterY - vbY;
        if (vbW > 0 && vbH > 0) { svgLogicalW = vbW; svgLogicalH = vbH; }
#else
        // librsvg 経路: (data, size) を直接渡す（NUL 終端は不要）。
        std::string xml(reinterpret_cast<const char*>(c->data.data()),
                        c->data.size());
        GError* err = nullptr;
        RsvgHandle* h = rsvg_handle_new_from_data(
            reinterpret_cast<const guint8*>(xml.data()),
            static_cast<gsize>(xml.size()), &err);
        if (err) g_error_free(err);
        if (!h) return fail();
        rsvg_handle_set_dpi(h, 96.0);
        double sw = 0, sh = 0;
        double vbX = 0, vbY = 0, vbW = 0, vbH = 0;
        {
            gboolean hw = FALSE, hh = FALSE, hv = FALSE;
            RsvgLength lw0, lh0;
            RsvgRectangle vb0;
            rsvg_handle_get_intrinsic_dimensions(h, &hw, &lw0, &hh, &lh0,
                                                 &hv, &vb0);
            if (hv && std::isfinite(vb0.width) && vb0.width > 0 &&
                std::isfinite(vb0.height) && vb0.height > 0) {
                vbX = vb0.x; vbY = vb0.y;
                vbW = vb0.width; vbH = vb0.height;
            }
        }
        bool sized = rsvg_handle_get_intrinsic_size_in_pixels(h, &sw, &sh);
        if (!sized) {
            gboolean hasW, hasH, hasVb;
            RsvgLength lw, lh;
            RsvgRectangle vb;
            rsvg_handle_get_intrinsic_dimensions(h, &hasW, &lw, &hasH,
                                                 &lh, &hasVb, &vb);
            bool badDim =
                (hasW && !(std::isfinite(lw.length) && lw.length > 0)) ||
                (hasH && !(std::isfinite(lh.length) && lh.length > 0));
            if (!badDim && hasVb && std::isfinite(vb.width) &&
                vb.width > 0 && std::isfinite(vb.height) &&
                vb.height > 0) {
                sw = vb.width;
                sh = vb.height;
                sized = true;
            }
        }
        if (!sized || !(std::isfinite(sw) && sw > 0) ||
            !(std::isfinite(sh) && sh > 0)) {
            g_object_unref(h);
            return fail();
        }
        // scratch-render 相当の 2x ラスタ化（bitmapResolution も掛ける）
        double rs = 2.0 * std::max(1.0, c->bitmapResolution);
        double rw = sw * rs, rh = sh * rs;
        if (!(std::isfinite(rs) && rs > 0 && std::isfinite(rw) &&
              std::isfinite(rh)) || rw > 8192.0 || rh > 8192.0 ||
            rw * rh > 64.0 * 1024.0 * 1024.0) {
            g_object_unref(h);
            return fail();
        }
        skin->w = static_cast<int>(std::ceil(rw));
        skin->h = static_cast<int>(std::ceil(rh));
        skin->scale = rs;
        skin->px.assign(static_cast<size_t>(skin->w) * skin->h * 4, 0);
        cairo_surface_t* surf = cairo_image_surface_create(
            CAIRO_FORMAT_ARGB32, skin->w, skin->h);
        cairo_status_t sst = cairo_surface_status(surf);
        cairo_t* cr =
            sst == CAIRO_STATUS_SUCCESS ? cairo_create(surf) : nullptr;
        if (!cr || cairo_status(cr) != CAIRO_STATUS_SUCCESS) {
            if (cr) cairo_destroy(cr);
            cairo_surface_destroy(surf);
            g_object_unref(h);
            return nullptr;
        }
        cairo_scale(cr, rs, rs);
        RsvgRectangle vp{0.0, 0.0, sw, sh};
        err = nullptr;
        bool rok = rsvg_handle_render_document(h, cr, &vp, &err);
        if (err) g_error_free(err);
        cairo_destroy(cr);
        g_object_unref(h);
        if (!rok) {
            cairo_surface_destroy(surf);
            return fail();
        }
        cairo_surface_flush(surf);
        const int stride = cairo_image_surface_get_stride(surf);
        const uint8_t* spx = cairo_image_surface_get_data(surf);
        for (int y = 0; y < skin->h; ++y) {
            const uint8_t* srow =
                spx + static_cast<size_t>(y) * stride;
            uint8_t* drow =
                skin->px.data() + static_cast<size_t>(y) * skin->w * 4;
            for (int x = 0; x < skin->w; ++x) {
                uint32_t v;
                std::memcpy(&v, srow + static_cast<size_t>(x) * 4, 4);
                unsigned a = v >> 24;
                uint8_t* o = drow + static_cast<size_t>(x) * 4;
                if (!a) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
                o[0] = static_cast<uint8_t>(std::min(
                    255u, (((v >> 16) & 0xFF) * 255 + a / 2) / a));
                o[1] = static_cast<uint8_t>(std::min(
                    255u, (((v >> 8) & 0xFF) * 255 + a / 2) / a));
                o[2] = static_cast<uint8_t>(
                    std::min(255u, ((v & 0xFF) * 255 + a / 2) / a));
                o[3] = static_cast<uint8_t>(a);
            }
        }
        cairo_surface_destroy(surf);
        // SVG の rotationCenter は論理 px（=svg px）。scratch-render は
        // viewBox 原点を引いてテクスチャ座標へ直す。
        skin->rcx = c->rotationCenterX - vbX;
        skin->rcy = c->rotationCenterY - vbY;
        if (vbW > 0 && vbH > 0) { svgLogicalW = vbW; svgLogicalH = vbH; }
#endif // XYO_HAVE_RSVG
        } // browser-prepared SVG or native fallback
    } else {
        int w = 0, h = 0;
        unsigned char* px =
            stbi_load_from_memory(c->data.data(),
                                  static_cast<int>(c->data.size()), &w, &h,
                                  nullptr, 4);
        if (!px) return fail();
        skin->w = w;
        skin->h = h;
        skin->scale = std::max(0.01, c->bitmapResolution);
        skin->px.assign(px, px + static_cast<size_t>(w) * h * 4);
        stbi_image_free(px);
        // ビットマップの rotationCenter は生画像 px — 論理単位
        // （=px/bitmapResolution）へ直して保持。drawable 側は
        // rcx*scale でテクセル座標を復元する（SVG 経路と同じ約束）。
        skin->rcx = c->rotationCenterX / skin->scale;
        skin->rcy = c->rotationCenterY / skin->scale;
    }
    skin->logicalW = skin->w / skin->scale;
    skin->logicalH = skin->h / skin->scale;
    if (svgLogicalW > 0 && svgLogicalH > 0) {
        skin->logicalW = svgLogicalW;
        skin->logicalH = svgLogicalH;
    }
    if (!cacheKey.path.empty()) {
        CachedSkinPixels toCache;
        toCache.w = skin->w;
        toCache.h = skin->h;
        toCache.scale = skin->scale;
        toCache.rcx = skin->rcx;
        toCache.rcy = skin->rcy;
        toCache.logicalW = skin->logicalW;
        toCache.logicalH = skin->logicalH;
        toCache.pixels = std::move(skin->px);
        writeSkinCache(cacheKey, toCache);
        skin->px = std::move(toCache.pixels);
    }
    } // cache miss

#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    // Only incur the one-time pixel scan in the explicitly enabled
    // hardware-DLSS alpha-safety mode. Legacy renderer remains unaffected.
    if (realDlssEnabled_) {
        const char* alphaSafe = std::getenv("XYO_DLSS_ALPHA_SAFE");
        const char* alphaBias = std::getenv("XYO_DLSS_ALPHA_BIAS");
        if ((alphaSafe && alphaSafe[0] == '1') ||
            (alphaBias && alphaBias[0] == '1')) {
            skin->hasIntrinsicTranslucency =
                render::hasInteriorTranslucency(
                    skin->px.data(), skin->w, skin->h);
        }
        // Geometry overrides only work for fully opaque costume texels.
        // Cache this condition once; do not rescan during playback.
        const char* rigid = std::getenv("XYO_DLSS_RIGID_MOTION");
        const char* affine = std::getenv("XYO_DLSS_AFFINE_MOTION");
        const char* coverage = std::getenv("XYO_DLSS_OPAQUE_COVERAGE");
        if ((rigid && rigid[0] == '1') ||
            (affine && affine[0] == '1')) {
            skin->fullyOpaqueForRigidMotion =
                skin->w > 0 && skin->h > 0 &&
                skin->px.size() == size_t(skin->w) * skin->h * 4;
            if (skin->fullyOpaqueForRigidMotion) {
                for (size_t i = 3; i < skin->px.size(); i += 4) {
                    if (skin->px[i] != 255) {
                        skin->fullyOpaqueForRigidMotion = false;
                        break;
                    }
                }
            }
            // Partial-alpha sprites are eligible only in the additional
            // affine + coverage experiment. Cache conservative opaque tiles
            // once per decoded costume, never per frame.
            if (!skin->fullyOpaqueForRigidMotion &&
                affine && affine[0] == '1' &&
                coverage && coverage[0] == '1') {
                auto mask = std::make_unique<render::DlssOpaqueCoverage>(
                    render::dlssBuildOpaqueCoverage(
                        skin->px, skin->w, skin->h));
                if (render::dlssCoverageHasOpaqueArea(*mask))
                    skin->dlssOpaqueCoverage = std::move(mask);
            }
        }
    }
#endif
    skin->tex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                  SDL_TEXTUREACCESS_STATIC, skin->w, skin->h);
    if (!skin->tex) return nullptr;
    SDL_UpdateTexture(skin->tex, nullptr, skin->px.data(), skin->w * 4);
    if (profileActive_) ++frameProfile_.textureUploads;
    SDL_SetTextureBlendMode(skin->tex, SDL_BLENDMODE_BLEND);
    if (traceSkin) {
        const double elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - startedSkin).count();
        std::fprintf(stderr, "[skinprof] %s %s %dx%d %.3fms cache=%s\n",
                     SStr::toUtf8(c->name).c_str(), c->dataFormat.c_str(),
                     skin->w, skin->h, elapsed,
                     cacheHit ? "hit" : "miss");
    }
    auto [it, _] = skins_.emplace(c, std::move(skin));
    return it->second.get();
}

SdlRenderer::Skin* SdlRenderer::skinForTarget(Target* t) {
    const Costume* c = t ? t->getCurrentCostume() : nullptr;
    if (!c) return nullptr;
    auto it = skins_.find(c);
    return it != skins_.end() ? it->second.get() : decodeCostume(c);
}
const SdlRenderer::Skin* SdlRenderer::skinForTarget(Target* t) const {
    return const_cast<SdlRenderer*>(this)->skinForTarget(t);
}

// ベーススキンにターゲットのエフェクトを適用した最終ビットマップ。
// エフェクト無しなら元のテクスチャ/画素をそのまま返す。
const SdlRenderer::Rendered* SdlRenderer::renderedFor(
        Target* t, const Skin* s, Rendered* out,
        const GraphicEffects* overrideFx) const {
    out->tex = s->tex;
    out->px = s->px.data();
    out->w = s->w;
    out->h = s->h;
    if (!t) return out;
    const GraphicEffects& effects = overrideFx ? *overrideFx : t->effects;
    if (!hasActiveEffects(effects)) return out;
    std::string key = effectKey(effects);
    Skin* mut = const_cast<Skin*>(s);
    auto it = mut->fx.find(key);
    if (it == mut->fx.end()) {
        RenderProfileTimer timing(profileActive_, frameProfile_.effectBuildMs);
        if (profileActive_) ++frameProfile_.effectBuilds;
        if (mut->fx.size() >= 24) {   // 値の連続変化での肥大化を全破棄で抑止
            for (auto& [k, v] : mut->fx)
                if (v.tex)
                    SDL_DestroyTexture(static_cast<SDL_Texture*>(v.tex));
            mut->fx.clear();
        }
        Skin::FxVariant v;
        if (std::getenv("XYO_FX_TRACE")) {
            static int logged = 0;
            if (logged++ < 40)
                std::fprintf(stderr, "[fx] sprite=%s size=%dx%d key=%s\n",
                    t->sprite ? SStr::toUtf8(t->sprite->name).c_str() : "(stage)",
                    s->w, s->h, key.c_str());
        }
        applyEffects(s->px.data(), s->w, s->h, effects, v.px);
        v.tex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                  SDL_TEXTUREACCESS_STATIC, s->w, s->h);
        if (v.tex) {
            SDL_UpdateTexture(static_cast<SDL_Texture*>(v.tex), nullptr,
                              v.px.data(), s->w * 4);
            if (profileActive_) ++frameProfile_.textureUploads;
            SDL_SetTextureBlendMode(static_cast<SDL_Texture*>(v.tex),
                                    SDL_BLENDMODE_BLEND);
        }
        it = mut->fx.emplace(std::move(key), std::move(v)).first;
    } else if (profileActive_) {
        ++frameProfile_.effectHits;
    }
    out->tex = static_cast<SDL_Texture*>(it->second.tex);
    out->px = it->second.px.data();
    return out;
}

// ====================================================== 変換 / サンプル ==

bool SdlRenderer::xformFor(const Drawable& d, const Skin& s,
                           DrawXform& out) const {
    Target* t = d.target;
    if (!t) return false;
    out.k = (t->size / 100.0) / s.scale;             // tex px → stage 論理 px
    out.cx = stageX(t->x);
    out.cy = stageY(t->y);
    double angleDeg = 0;
    out.dirScaleX = 1;
    if (!t->isStage) {
        if (t->rotationStyle == "all around") {
            angleDeg = t->direction - 90.0;
        } else if (t->rotationStyle == "left-right") {
            out.dirScaleX = t->direction < 0 ? -1.0 : 1.0;
        }
    }
    double rad = angleDeg * M_PI / 180.0;
    out.cos = std::cos(rad);
    out.sin = std::sin(rad);
    out.skinHalfW = s.logicalW / 2.0;
    out.skinHalfH = s.logicalH / 2.0;
    return true;
}

// stage 論理 px 座標 → skin texel RGBA。範囲外/透明は false。
bool SdlRenderer::skinPxAt(const Drawable& d, double px, double py,
                           uint8_t out[4], bool ignoreVisibility, bool ignoreGhost) const {
    Target* t = d.target;
    if (!t || (!t->visible && !t->isStage && !ignoreVisibility)) return false;
    const Skin* s = skinForTarget(t);
    if (!s || !s->w) return false;
    DrawXform f;
    if (!xformFor(d, *s, f)) return false;
    Rendered r;
    // Scratch collision/mask passes ignore the ghost alpha of the tester.
    const bool rawMask = ignoreGhost && t->effects.get("ghost") != 0;
    const Rendered* rd = rawMask ? nullptr : renderedFor(t, s, &r);
    if (rawMask) {
        r.px = s->px.data();
        r.w = s->w;
        r.h = s->h;
        rd = &r;
    }
    if (!rd->px) return false;

    // アンカー（回転中心）からのオフセットを逆変換
    double dx = px - f.cx;
    double dy = py - f.cy;
    double lx = dx * f.cos + dy * f.sin;   // 逆回転
    double ly = -dx * f.sin + dy * f.cos;
    lx *= f.dirScaleX;
    // 論理 → テクスチャ px（回転中心が origin）
    double k = t->size / 100.0;
    double tx = (lx / k + s->rcx) * s->scale;
    double ty = (ly / k + s->rcy) * s->scale;
    int ix = static_cast<int>(std::floor(tx));
    int iy = static_cast<int>(std::floor(ty));
    if (ix < 0 || iy < 0 || ix >= rd->w || iy >= rd->h) return false;
    const uint8_t* p = &rd->px[(static_cast<size_t>(iy) * rd->w + ix) * 4];
    if (p[3] < 10) return false;
    out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = p[3];
    return true;
}

// 背面→前面の全レイヤ（backdrop → pen → sprite）を合成サンプル
bool SdlRenderer::stageColorAt(double px, double py, int skipId,
                               uint8_t out[4]) const {
    // Scratch samples color only on the 480x360 stage, never off-screen
    // even when a partially off-stage costume has matching pixels there.
    if (!(px >= 0.0 && px < stageW_ && py >= 0.0 && py < stageH_))
        return false;
    // Ensure queued pen draws are visible to colour-sensing reporters.
    const_cast<SdlRenderer*>(this)->penFlushCpuBatch();
    const_cast<SdlRenderer*>(this)->penSyncCpu();
    std::vector<const Drawable*> order;
    order.reserve(drawables_.size());
    for (auto& [id, d] : drawables_) order.push_back(&d);
    std::sort(order.begin(), order.end(), [](const Drawable* a, const Drawable* b) {
        return a->order > b->order;
    });

    // Front-to-back alpha compositing. The pen layer stores premultiplied
    // colours, but skins contain straight-alpha RGBA. A partially ghosted
    // target must blend with the layers behind it before colour matching.
    double rgb[3] = {0, 0, 0};
    double remaining = 1.0;
    auto blend = [&](const uint8_t* rgba, bool premultiplied) {
        const double alpha = rgba[3] / 255.0;
        for (int i = 0; i < 3; ++i)
            rgb[i] += remaining * (premultiplied ? rgba[i] : rgba[i] * alpha);
        remaining *= 1.0 - alpha;
    };
    uint8_t sample[4];
    for (const Drawable* d : order) {
        if (d->id == skipId || d->group != "sprite") continue;
        if (skinPxAt(*d, px, py, sample)) {
            if (remaining == 1.0 && sample[3] == 255) {
                std::memcpy(out, sample, 4);
                return true;
            }
            blend(sample, false);
            if (remaining <= 0.0) break;
        }
    }
    if (remaining > 0.0 && penTex_ && penW_ > 0) {
        const int ix = static_cast<int>(px * penScale_);
        const int iy = static_cast<int>(py * penScale_);
        if (ix >= 0 && iy >= 0 && ix < penW_ && iy < penH_) {
            const uint8_t* p =
                &penPx_[(static_cast<size_t>(iy) * penW_ + ix) * 4];
            if (p[3]) blend(p, true);
        }
    }
    if (remaining > 0.0) {
        for (const Drawable* d : order) {
            if (d->id == skipId || d->group != "backdrop") continue;
            if (skinPxAt(*d, px, py, sample)) {
                blend(sample, false);
                if (remaining <= 0.0) break;
            }
        }
    }
    for (int i = 0; i < 3; ++i)
        out[i] = penTo255(rgb[i] + 255.0 * remaining);
    out[3] = 255;
    return true;
}

// ========================================================= RendererAPI ==

int SdlRenderer::pick(double clientX, double clientY) {
    // client 座標（canvas 左上原点）→ stage 論理 px
    double s = stageRect_.w / double(stageW_);
    double px = clientX / s;
    double py = clientY / s;
    std::vector<const Drawable*> order;
    for (auto& [id, d] : drawables_)
        if (d.group == "sprite") order.push_back(&d);
    std::sort(order.begin(), order.end(),
              [](const Drawable* a, const Drawable* b) {
                  return a->order > b->order;
              });
    uint8_t px4[4];
    for (const Drawable* d : order)
        if (skinPxAt(*d, px, py, px4)) return d->id;
    return -1;
}

void SdlRenderer::getDrawableBounds(int drawableID, double* b) const {
    b[0] = b[1] = b[2] = b[3] = 0;
    const Drawable* d = drawableFor(drawableID);
    if (!d || !d->target) return;
    const Skin* s = skinForTarget(d->target);
    if (!s) return;
    DrawXform f;
    if (!xformFor(*d, *s, f)) return;
    // 4 隅を回転して AABB
    Target* t = d->target;
    double k = (t->size / 100.0);
    double corners[4][2] = {
        {-s->rcx, -s->rcy},
        {s->logicalW - s->rcx, -s->rcy},
        {-s->rcx, s->logicalH - s->rcy},
        {s->logicalW - s->rcx, s->logicalH - s->rcy},
    };
    double l = 1e9, r = -1e9, tp = 1e9, bt = -1e9;
    for (auto& c : corners) {
        double lx = c[0] * f.dirScaleX * k;
        double ly = c[1] * k;
        double rx = lx * f.cos - ly * f.sin;
        double ry = lx * f.sin + ly * f.cos;
        double sx = f.cx + rx, sy = f.cy + ry;
        l = std::min(l, sx); r = std::max(r, sx);
        tp = std::min(tp, sy); bt = std::max(bt, sy);
    }
    b[0] = scratchX(l); b[1] = scratchX(r);
    b[2] = scratchY(tp); b[3] = scratchY(bt);
}

bool SdlRenderer::hasDrawable(int drawableID) const {
    return drawableFor(drawableID) != nullptr;
}

void SdlRenderer::getFencedPosition(int drawableID, double& x, double& y,
                                    bool fencing) const {
    if (!fencing) return;
    // 同一 drawable が連続で動く（ペン描画の典型）ので map 引きを 1 回に
    // 抑える。destroyDrawable で必ず無効化する。
    const Drawable* d;
    if (drawableID == lastFenceId_ && lastFenceDrawable_) {
        d = lastFenceDrawable_;
    } else {
        d = drawableFor(drawableID);
        if (!d || !d->target) return;
        lastFenceId_ = drawableID;
        lastFenceDrawable_ = d;
    }
    Target* t = d->target;
    // 中央付近は clamp 余地なし — 位置が安全範囲内なら即返す。
    // 安全範囲はステージ寸法に依存するので毎回 2 回の減算で求める。
    if (d->fenceValid) {
        const double fx = stageW_ / 2.0 - d->fenceInset -
                          d->fenceMaxAbsRx - 1.0;
        const double fy = stageH_ / 2.0 - d->fenceInset -
                          d->fenceMaxAbsRy - 1.0;
        if (x > -fx && x < fx && y > -fy && y < fy) return;
    }
    double bounds[4] = {t->x, t->x, t->y, t->y};
    // 4 隅の回転後オフセットは (costume, size, direction, rotation style)
    // のみに依存 — 移動のたびに skin 引き・cos/sin・4 隅変換をやらない。
    // bounds の合成順序は元実装（cx+rx → scratchX）と同一に保つ。
    const Costume* c = t->getCurrentCostume();
    if (c) {
        static const bool oldFence =
            std::getenv("XYO_PEN_FENCE_OLD") != nullptr;
        if (oldFence) {
            getDrawableBounds(drawableID, bounds);
        } else {
            if (!d->fenceValid || d->fenceCostume != c ||
                d->fenceSize != t->size || d->fenceDir != t->direction ||
                d->fenceW != 0 || d->fenceRot != t->rotationStyle) {
                const Skin* s = skinForTarget(t);
                d->fenceValid = false;
                if (s) {
                    DrawXform f;
                    if (xformFor(*d, *s, f)) {
                        const double k = t->size / 100.0;
                        const double corners[4][2] = {
                            {-s->rcx, -s->rcy},
                            {s->logicalW - s->rcx, -s->rcy},
                            {-s->rcx, s->logicalH - s->rcy},
                            {s->logicalW - s->rcx, s->logicalH - s->rcy},
                        };
                        for (int i = 0; i < 4; ++i) {
                            const double lx =
                                corners[i][0] * f.dirScaleX * k;
                            const double ly = corners[i][1] * k;
                            d->fenceRx[i] = lx * f.cos - ly * f.sin;
                            d->fenceRy[i] = lx * f.sin + ly * f.cos;
                        }
                        // 4 隅の min/max と位置非依存のフェンス幅を前計算
                        double minRx = 1e9, maxRx = -1e9;
                        double minRy = 1e9, maxRy = -1e9;
                        for (int i = 0; i < 4; ++i) {
                            minRx = std::min(minRx, d->fenceRx[i]);
                            maxRx = std::max(maxRx, d->fenceRx[i]);
                            minRy = std::min(minRy, d->fenceRy[i]);
                            maxRy = std::max(maxRy, d->fenceRy[i]);
                        }
                        const double relW = maxRx - minRx;
                        const double relH = maxRy - minRy;
                        const double inset2 = std::floor(
                            std::min(relW, relH) / 2);
                        d->fenceMinRx = minRx;
                        d->fenceMaxRx = maxRx;
                        d->fenceMinRy = minRy;
                        d->fenceMaxRy = maxRy;
                        d->fenceInset = std::min(15.0, inset2);
                        d->fenceMaxAbsRx = std::max(std::abs(minRx),
                                                    std::abs(maxRx));
                        d->fenceMaxAbsRy = std::max(std::abs(minRy),
                                                    std::abs(maxRy));
                        d->fenceValid = true;
                    }
                }
                d->fenceCostume = c;
                d->fenceSize = t->size;
                d->fenceDir = t->direction;
                d->fenceRot = t->rotationStyle;
            }
            if (d->fenceValid) {
                // min(cx + rx[i]) == cx + min(rx[i]) は丸め込みでも厳密。
                // 前計算した min/max を使い、毎移動のループを省く。
                const double cx = stageX(t->x), cy = stageY(t->y);
                bounds[0] = scratchX(cx + d->fenceMinRx);
                bounds[1] = scratchX(cx + d->fenceMaxRx);
                bounds[2] = scratchY(cy + d->fenceMinRy);
                bounds[3] = scratchY(cy + d->fenceMaxRy);
            }
        }
    }
    // inset は位置非依存（bounds の幅から決まる）— キャッシュ済み。
    double sx, sy;
    if (d->fenceValid) {
        sx = stageW_ / 2.0 - d->fenceInset;
        sy = stageH_ / 2.0 - d->fenceInset;
    } else {
        const double inset = std::floor(
            std::min(bounds[1] - bounds[0], bounds[2] - bounds[3]) / 2);
        sx = stageW_ / 2.0 - std::min(15.0, inset);
        sy = stageH_ / 2.0 - std::min(15.0, inset);
    }
    const double dx = x - t->x, dy = y - t->y;
    if (bounds[1] + dx < -sx) x = std::ceil(t->x - (sx + bounds[1]));
    else if (bounds[0] + dx > sx) x = std::floor(t->x + (sx - bounds[0]));
    if (bounds[2] + dy < -sy) y = std::ceil(t->y - (sy + bounds[2]));
    else if (bounds[3] + dy > sy) y = std::floor(t->y + (sy - bounds[3]));
}

void SdlRenderer::getCurrentSkinSize(int drawableID, double& w,
                                     double& h) const {
    w = h = 1;
    const Drawable* d = drawableFor(drawableID);
    if (!d || !d->target) return;
    const Skin* s = skinForTarget(d->target);
    if (s) { w = s->logicalW; h = s->logicalH; return; }
#ifdef XYO_HAVE_RSVG
    // librsvg cannot make a texture for a zero-sized SVG, but Scratch still
    // uses its intrinsic (zero) dimensions when clamping sprite size.
    const Costume* costume = d->target->getCurrentCostume();
    if (costume && costume->dataFormat == "svg" && !costume->data.empty()) {
        GError* error = nullptr;
        RsvgHandle* handle = rsvg_handle_new_from_data(
            costume->data.data(), costume->data.size(), &error);
        if (error) g_error_free(error);
        if (handle) {
            gboolean hasWidth = FALSE, hasHeight = FALSE, hasViewBox = FALSE;
            RsvgLength width{}, height{};
            RsvgRectangle viewBox{};
            rsvg_handle_get_intrinsic_dimensions(handle, &hasWidth, &width,
                &hasHeight, &height, &hasViewBox, &viewBox);
            if (hasWidth && hasHeight && width.length == 0 && height.length == 0)
                w = h = 0;
            g_object_unref(handle);
        }
    }
#endif
}

double SdlRenderer::setDrawableOrder(int drawableID, double order,
                                     const char* group, bool isRelative) {
    Drawable* d = drawableFor(drawableID);
    if (!d) return 0;
    if (group && *group) d->group = group;
    // Scratch layer changes are display-list splices, not numeric additions
    // to the previous layer order. Keep the affected group densely indexed.
    std::vector<Drawable*> layers;
    for (auto& [id, item] : drawables_)
        if (item.group == d->group) layers.push_back(&item);
    std::sort(layers.begin(), layers.end(), [](const Drawable* a, const Drawable* b) {
        return a->order == b->order ? a->id < b->id : a->order < b->order;
    });
    auto at = std::find(layers.begin(), layers.end(), d);
    const int oldIndex = static_cast<int>(at - layers.begin());
    layers.erase(at);
    int newIndex = oldIndex;
    if (std::isinf(order)) {
        newIndex = order > 0 ? static_cast<int>(layers.size()) : 0;
    } else if (isRelative) {
        if (!std::isnan(order)) {
            const double dest = std::clamp(double(oldIndex) + order, 0.0,
                                           double(layers.size()));
            newIndex = static_cast<int>(dest);
        }
    } else {
        // Clones are inserted immediately behind their parent. The caller
        // supplies the parent's layer value, and insertion is before it.
        if (!std::isnan(order)) {
            newIndex = static_cast<int>(std::lower_bound(
                layers.begin(), layers.end(), order,
                [](const Drawable* item, double value) { return item->order < value; })
                - layers.begin());
        }
    }
    layers.insert(layers.begin() + newIndex, d);
    for (size_t i = 0; i < layers.size(); ++i)
        layers[i]->order = static_cast<double>(i);
    return d->order;
}

void SdlRenderer::releaseGpuEffectTexture(Drawable& d) {
    if (d.gpuEffectTexture) {
        SDL_DestroyTexture(d.gpuEffectTexture);
        d.gpuEffectTexture = nullptr;
        gpuEffectCacheBytes_ -= d.gpuEffectBytes;
    }
    d.gpuEffectBytes = 0;
    d.gpuEffectSource = nullptr;
    d.gpuEffectKey.clear();
    d.gpuEffectLastUsed = 0;
}

void SdlRenderer::budgetGpuEffectTexture(const Drawable& current, size_t bytes) {
    // LRU eviction is needed only when a new effect texture is allocated.
    // Avoid scans or allocation overhead on every normal frame.
    while (gpuEffectCacheBytes_ + bytes > gpuEffectMaxBytes_) {
        Drawable* oldest = nullptr;
        for (auto& [id, other] : drawables_) {
            if (&other == &current || !other.gpuEffectTexture) continue;
            if (!oldest || other.gpuEffectLastUsed < oldest->gpuEffectLastUsed)
                oldest = &other;
        }
        if (!oldest) break; // One oversized costume may exceed the soft limit.
        SDL_RenderFlush(renderer_); // Flush any queued copies before destruction.
        releaseGpuEffectTexture(*oldest);
    }
}

void SdlRenderer::destroyDrawable(int drawableID) {
    auto it = drawables_.find(drawableID);
    if (it != drawables_.end()) {
        releaseGpuEffectTexture(it->second);
        drawables_.erase(it);
    }
    if (lastFenceId_ == drawableID) {
        lastFenceId_ = -1;
        lastFenceDrawable_ = nullptr;
    }
}

void SdlRenderer::emitVisualChange(Target*) {
    // draw() は毎フレーム target 状態を読み直すためキャッシュ無効化は不要
}

std::vector<int> SdlRenderer::drawableOrder() const {
    std::vector<const Drawable*> order;
    order.reserve(drawables_.size());
    for (auto& [id, d] : drawables_) order.push_back(&d);
    std::sort(order.begin(), order.end(),
              [](const Drawable* a, const Drawable* b) {
                  if (a->group != b->group) return a->group < b->group;
                  return a->order < b->order;
              });
    std::vector<int> out;
    for (const Drawable* d : order) out.push_back(d->id);
    return out;
}

int SdlRenderer::drawableOfTarget(Target* t) const {
    for (auto& [id, d] : drawables_)
        if (d.target == t) return id;
    return -1;
}

// ------------------------------------------------------------ タッチ判定

bool SdlRenderer::drawableTouching(int drawableID, double x, double y) {
    RenderProfileTimer timing(profileActive_, frameProfile_.collisionMs);
    if (profileActive_) ++frameProfile_.collisionCalls;
    const Drawable* d = drawableFor(drawableID);
    if (!d) return false;
    uint8_t px4[4];
    // RenderWebGL.drawableTouching はクライアント(canvas)座標を受け取る。
    // pick() と同じく client → stage 論理 px に変換してからサンプルする。
    double s = stageRect_.w / double(stageW_);
    return skinPxAt(*d, x / s, y / s, px4);
}

bool SdlRenderer::isTouchingDrawables(int drawableID, const int* others,
                                      size_t n) {
    RenderProfileTimer timing(profileActive_, frameProfile_.collisionMs);
    if (profileActive_) ++frameProfile_.collisionCalls;
    const Drawable* a = drawableFor(drawableID);
    if (!a || !a->target || !a->target->visible) return false;
    const Skin* sa = skinForTarget(a->target);
    if (!sa) return false;
    // 自身の AABB（stage px）
    double ab[4];
    getDrawableBounds(drawableID, ab);
    double ax0 = stageX(std::min(ab[0], ab[1]));
    double ax1 = stageX(std::max(ab[0], ab[1]));
    double ay0 = stageY(std::max(ab[2], ab[3]));
    double ay1 = stageY(std::min(ab[2], ab[3]));
    for (size_t i = 0; i < n; ++i) {
        const Drawable* b = drawableFor(others[i]);
        if (!b || !b->target || !b->target->visible || b->id == a->id)
            continue;
        if (!skinForTarget(b->target)) continue;
        double bb[4];
        getDrawableBounds(others[i], bb);
        double bx0 = stageX(std::min(bb[0], bb[1]));
        double bx1 = stageX(std::max(bb[0], bb[1]));
        double by0 = stageY(std::max(bb[2], bb[3]));
        double by1 = stageY(std::min(bb[2], bb[3]));
        int x0 = static_cast<int>(std::max(ax0, bx0));
        int x1 = static_cast<int>(std::ceil(std::min(ax1, bx1)));
        int y0 = static_cast<int>(std::max(ay0, by0));
        int y1 = static_cast<int>(std::ceil(std::min(ay1, by1)));
        // The Scratch CPU hit test also samples the shared boundary when two
        // costumes meet exactly. Check the raw AABBs first so a subpixel gap
        // does not falsely count as contact.
        const double left = std::max(ax0, bx0), right = std::min(ax1, bx1);
        const double top = std::max(ay0, by0), bottom = std::min(ay1, by1);
        if (left > right || top > bottom) continue;
        if (left >= stageW_ || right < 0.0 ||
            top >= stageH_ || bottom < 0.0) continue;
        x0 = std::clamp(x0, 0, stageW_);
        x1 = std::clamp(x1, 0, stageW_);
        y0 = std::clamp(y0, 0, stageH_);
        y1 = std::clamp(y1, 0, stageH_);
        if (left == right || top == bottom) {
            constexpr double eps = 1e-6;
            // At a shared boundary, sample a point infinitesimally inside
            // each costume; their respective interiors are on opposite sides.
            for (int y = static_cast<int>(std::floor(top)); y <= static_cast<int>(std::ceil(bottom)); ++y) {
                const double py = top == bottom ? top : std::clamp(y + 0.5, top, bottom);
                for (int x = static_cast<int>(std::floor(left)); x <= static_cast<int>(std::ceil(right)); ++x) {
                    const double px = left == right ? left : std::clamp(x + 0.5, left, right);
                    auto inside = [&](const Drawable& item) {
                        if (!(px >= 0.0 && px < stageW_ &&
                              py >= 0.0 && py < stageH_)) return false;
                        uint8_t color[4];
                        for (double dx : {-eps, eps}) for (double dy : {-eps, eps})
                            if (skinPxAt(item, px + dx, py + dy, color, false, true)) return true;
                        return false;
                    };
                    if (inside(*a) && inside(*b)) return true;
                }
            }
            continue;
        }
        if (x0 >= x1 || y0 >= y1) continue;
        uint8_t pa[4], pb[4];
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                if (skinPxAt(*a, x + 0.5, y + 0.5, pa, false, true) &&
                    skinPxAt(*b, x + 0.5, y + 0.5, pb, false, true))
                    return true;
    }
    return false;
}

// scratch-render の colorMatches 準拠: RGB をビットマスクで量子化して比較する
// （R/G は上位 5bit、B は上位 4bit）。±5 の距離比較は AA 画素で結果が変わる。
static inline bool colorMatches(uint8_t r, uint8_t g, uint8_t b, uint8_t tr,
                                uint8_t tg, uint8_t tb) {
    return (r & 0xF8) == (tr & 0xF8) && (g & 0xF8) == (tg & 0xF8) &&
           (b & 0xF0) == (tb & 0xF0);
}

// scratch-render uses 6 high bits per channel for the sprite-mask colour,
// independently of the 5/5/4 tolerance for the background target colour.
static inline bool maskColorMatches(uint8_t r, uint8_t g, uint8_t b,
                                    uint8_t tr, uint8_t tg, uint8_t tb) {
    return (r & 0xFC) == (tr & 0xFC) && (g & 0xFC) == (tg & 0xFC) &&
           (b & 0xFC) == (tb & 0xFC);
}

bool SdlRenderer::isTouchingColor(int drawableID, uint32_t rgb) {
    RenderProfileTimer timing(profileActive_, frameProfile_.collisionMs);
    if (profileActive_) ++frameProfile_.collisionCalls;
    const Drawable* d = drawableFor(drawableID);
    if (!d || !d->target) return false;
    double b[4];
    getDrawableBounds(drawableID, b);
    int x0 = std::clamp(static_cast<int>(stageX(std::min(b[0], b[1]))), 0, stageW_);
    int x1 = std::clamp(static_cast<int>(std::ceil(stageX(std::max(b[0], b[1])))), 0, stageW_);
    int y0 = std::clamp(static_cast<int>(stageY(std::max(b[2], b[3]))), 0, stageH_);
    int y1 = std::clamp(static_cast<int>(std::ceil(stageY(std::min(b[2], b[3])))), 0, stageH_);
    uint8_t self[4], behind[4];
    uint8_t tr = (rgb >> 16) & 0xFF, tg = (rgb >> 8) & 0xFF, tb = rgb & 0xFF;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            if (!skinPxAt(*d, x + 0.5, y + 0.5, self, true, true)) continue;
            if (!stageColorAt(x + 0.5, y + 0.5, drawableID, behind)) continue;
            if (colorMatches(behind[0], behind[1], behind[2], tr, tg, tb))
                return true;
        }
    // Scratch's collision scan includes points at shared costume edges.
    // Probe infinitesimally inside the tester and outside the same boundary.
    constexpr double eps = 1e-5;
    const double left = stageX(std::min(b[0], b[1]));
    const double right = stageX(std::max(b[0], b[1]));
    const double top = stageY(std::max(b[2], b[3]));
    const double bottom = stageY(std::min(b[2], b[3]));
    auto edgeMatches = [&](double x, double y, double outwardX, double outwardY) {
        if (!skinPxAt(*d, x - outwardX, y - outwardY, self, true, true))
            return false;
        if (!stageColorAt(x + outwardX, y + outwardY, drawableID, behind))
            return false;
        return colorMatches(behind[0], behind[1], behind[2], tr, tg, tb);
    };
    for (int y = std::max(0, static_cast<int>(std::floor(top)));
         y <= std::min(static_cast<int>(stageH_), static_cast<int>(std::ceil(bottom))); ++y) {
        const double py = y + 0.5;
        if (edgeMatches(left, py, -eps, 0) || edgeMatches(right, py, eps, 0))
            return true;
    }
    for (int x = std::max(0, static_cast<int>(std::floor(left)));
         x <= std::min(static_cast<int>(stageW_), static_cast<int>(std::ceil(right))); ++x) {
        const double px = x + 0.5;
        if (edgeMatches(px, top, 0, -eps) || edgeMatches(px, bottom, 0, eps))
            return true;
    }
    return false;
}

bool SdlRenderer::colorTouchingColor(uint32_t color, uint32_t target,
                                     int drawableID) {
    RenderProfileTimer timing(profileActive_, frameProfile_.collisionMs);
    if (profileActive_) ++frameProfile_.collisionCalls;
    const Drawable* d = drawableFor(drawableID);
    if (!d || !d->target) return false;
    double b[4];
    getDrawableBounds(drawableID, b);
    // Scratch tests colour overlap only within the stage. Offstage skin
    // pixels must not match, even when the two costumes intersect there.
    const int x0 = std::clamp(static_cast<int>(stageX(std::min(b[0], b[1]))), 0, stageW_);
    const int x1 = std::clamp(static_cast<int>(std::ceil(stageX(std::max(b[0], b[1])))), 0, stageW_);
    const int y0 = std::clamp(static_cast<int>(stageY(std::max(b[2], b[3]))), 0, stageH_);
    const int y1 = std::clamp(static_cast<int>(std::ceil(stageY(std::min(b[2], b[3])))), 0, stageH_);
    uint8_t c1r = (color >> 16) & 0xFF, c1g = (color >> 8) & 0xFF,
            c1b = color & 0xFF;
    uint8_t c2r = (target >> 16) & 0xFF, c2g = (target >> 8) & 0xFF,
            c2b = target & 0xFF;
    uint8_t self[4], behind[4];
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            if (!skinPxAt(*d, x + 0.5, y + 0.5, self, true, true)) continue;
            if (!maskColorMatches(self[0], self[1], self[2], c1r, c1g, c1b))
                continue;
            if (!stageColorAt(x + 0.5, y + 0.5, drawableID, behind)) continue;
            if (colorMatches(behind[0], behind[1], behind[2], c2r, c2g, c2b))
                return true;
        }
    return false;
}

// ================================================================ ペン ===

int SdlRenderer::createPenSkin() {
    penEnsure();
    return penSkinId_;
}

std::pair<int, int> SdlRenderer::desiredPenSize() const {
    if (!highQualityPen_ || stageRect_.w <= 0 || stageRect_.h <= 0)
        return {stageW_, stageH_};
    // SDL renderer coordinates are window points on HiDPI displays. Convert
    // the stage rectangle to render-target pixels rather than assuming 1:1.
    double outputScale = 1.0;
    if (renderer_ && window_) {
        int rw = 0, rh = 0, ww = 0, wh = 0;
        SDL_GetRendererOutputSize(renderer_, &rw, &rh);
        SDL_GetWindowSize(window_, &ww, &wh);
        if (rw > 0 && rh > 0 && ww > 0 && wh > 0)
            outputScale = std::min(double(rw) / ww, double(rh) / wh);
    }
    const double factor = std::max(1.0,
        std::min(double(stageRect_.w) * outputScale / stageW_,
                 double(stageRect_.h) * outputScale / stageH_) *
            renderScale_);
    // Avoid excessive allocations and SDL/GL maximum texture dimensions.
    int maxDim = 8192;
    SDL_RendererInfo info{};
    if (renderer_ && SDL_GetRendererInfo(renderer_, &info) == 0) {
        if (info.max_texture_width > 0)
            maxDim = std::min(maxDim, int(info.max_texture_width));
        if (info.max_texture_height > 0)
            maxDim = std::min(maxDim, int(info.max_texture_height));
    }
    const double safe = std::min(factor, double(maxDim) /
        double(std::max(stageW_, stageH_)));
    if (safe <= 1.0) return {stageW_, stageH_};
    return {std::max(stageW_, int(std::lround(stageW_ * safe))),
            std::max(stageH_, int(std::lround(stageH_ * safe)))};
}

void SdlRenderer::penEnsure() {
    if (penTex_) return;
    const auto [w, h] = desiredPenSize();
    penW_ = w;
    penH_ = h;
    penScale_ = double(penW_) / stageW_;
    penPx_.assign(static_cast<size_t>(penW_) * penH_ * 4, 0);
    penUploadPx_.assign(penPx_.size(), 0);
    penTex_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                SDL_TEXTUREACCESS_STREAMING, penW_, penH_);
    if (penTex_) SDL_SetTextureBlendMode(penTex_, SDL_BLENDMODE_BLEND);
    penSkinId_ = 1;
    penDirty_ = true;
#if defined(XYO_PEN_GL)
    if (!glPen_ && !initGlPen() && std::getenv("XYO_DEBUG"))
        std::fprintf(stderr, "GL pen unavailable; CPU raster\n");
#endif
}

// Resize the persistent pen layer as the stage display resolution changes.
// Preserve accumulated strokes by resampling premultiplied RGBA pixels.
// Pending GPU/CPU strokes must be committed before changing dimensions.
void SdlRenderer::penResizeIfNeeded() {
    if (!penTex_) return;
    const auto [newW, newH] = desiredPenSize();
    if (newW == penW_ && newH == penH_) return;
    SDL_Texture* nextTex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                             SDL_TEXTUREACCESS_STREAMING,
                                             newW, newH);
    if (!nextTex) return;
    SDL_SetTextureBlendMode(nextTex, SDL_BLENDMODE_BLEND);

    penFlushCpuBatch();
    penSyncCpu();   // includes outstanding GL strokes and FBO readback
    const int oldW = penW_, oldH = penH_;
    std::vector<uint8_t> pixels(size_t(newW) * newH * 4);
    for (int y = 0; y < newH; ++y) {
        const double fy = (y + 0.5) * double(oldH) / newH - 0.5;
        const int ya = std::clamp(int(std::floor(fy)), 0, oldH - 1);
        const int yb = std::min(ya + 1, oldH - 1);
        const double wy = std::clamp(fy, 0.0, double(oldH - 1)) - ya;
        for (int x = 0; x < newW; ++x) {
            const double fx = (x + 0.5) * double(oldW) / newW - 0.5;
            const int xa = std::clamp(int(std::floor(fx)), 0, oldW - 1);
            const int xb = std::min(xa + 1, oldW - 1);
            const double wx = std::clamp(fx, 0.0, double(oldW - 1)) - xa;
            const auto p00 = (size_t(ya) * oldW + xa) * 4;
            const auto p10 = (size_t(ya) * oldW + xb) * 4;
            const auto p01 = (size_t(yb) * oldW + xa) * 4;
            const auto p11 = (size_t(yb) * oldW + xb) * 4;
            const size_t dest = (size_t(y) * newW + x) * 4;
            for (int channel = 0; channel < 4; ++channel) {
                const double top =
                    penPx_[p00 + channel] * (1.0 - wx) +
                    penPx_[p10 + channel] * wx;
                const double bottom =
                    penPx_[p01 + channel] * (1.0 - wx) +
                    penPx_[p11 + channel] * wx;
                pixels[dest + channel] = penTo255(
                    top * (1.0 - wy) + bottom * wy);
            }
        }
    }

    // Allocate a GL-compatible bottom-up copy. This also preserves the
    // texture's premultiplied-alpha representation on the GPU.
#if defined(XYO_PEN_GL)
    std::vector<uint8_t> flipped;
    if (penGpu()) {
        flipped.resize(pixels.size());
        const size_t row = size_t(newW) * 4;
        for (int y = 0; y < newH; ++y)
            std::memcpy(flipped.data() + size_t(y) * row,
                        pixels.data() + size_t(newH - 1 - y) * row, row);
    }
#endif

    penW_ = newW;
    penH_ = newH;
    penScale_ = double(newW) / stageW_;
    penPx_ = std::move(pixels);
    penUploadPx_.resize(penPx_.size());
    penAcc_.clear();
    penRowOpen_.clear();
    penKernelNext_ = 0;
    for (auto& kernel : penKernels_) kernel.width = -1;
    penDirty_ = true;
#if defined(XYO_PEN_GL)
    if (penGpu()) {
        GlPen& g = *glPen_;
        if (SDL_GL_MakeCurrent(window_, g.ctx) == 0) {
            glBindTexture(GL_TEXTURE_2D, g.tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, newW, newH, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, flipped.data());
            g.interop = false;
            g.upTex = 0;
            glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, g.tex, 0);
            // Restore direct SDL/GL interop when contexts share resources.
            if (g.shared && sdlGlCtx_ &&
                SDL_GL_MakeCurrent(window_, sdlGlCtx_) == 0) {
                GLint prior = 0, id = 0;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &prior);
                if (SDL_GL_BindTexture(nextTex, nullptr, nullptr) == 0) {
                    glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
                    SDL_GL_UnbindTexture(nextTex);
                }
                glBindTexture(GL_TEXTURE_2D, GLuint(prior));
                if (SDL_GL_MakeCurrent(window_, g.ctx) == 0 && id > 0) {
                    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
                    glFramebufferTexture2D(GL_FRAMEBUFFER,
                                           GL_COLOR_ATTACHMENT0,
                                           GL_TEXTURE_2D, GLuint(id), 0);
                    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                        GL_FRAMEBUFFER_COMPLETE) {
                        SDL_BlendMode blend = SDL_ComposeCustomBlendMode(
                            SDL_BLENDFACTOR_ONE,
                            SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                            SDL_BLENDOPERATION_ADD,
                            SDL_BLENDFACTOR_ONE,
                            SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                            SDL_BLENDOPERATION_ADD);
                        if (blend != SDL_BLENDMODE_INVALID &&
                            SDL_SetTextureBlendMode(nextTex, blend) == 0) {
                            g.interop = true;
                            g.upTex = GLuint(id);
                            glBindTexture(GL_TEXTURE_2D, GLuint(id));
                            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, newW, newH,
                                            GL_RGBA, GL_UNSIGNED_BYTE,
                                            flipped.data());
                        }
                    }
                }
            }
            if (SDL_GL_MakeCurrent(window_, g.ctx) == 0) {
                glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
                if (!g.interop)
                    glFramebufferTexture2D(GL_FRAMEBUFFER,
                                           GL_COLOR_ATTACHMENT0,
                                           GL_TEXTURE_2D, g.tex, 0);
                g.ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                       GL_FRAMEBUFFER_COMPLETE;
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
            } else {
                g.ok = false; // fail closed: CPU owns preserved pixels
            }
            g.readback.clear();
            g.fboDirty = false;
            g.sdlTexDirty = true;
        } else {
            g.ok = false;
        }
    }
#endif
    SDL_DestroyTexture(penTex_);
    penTex_ = nextTex;
    if (std::getenv("XYO_DEBUG"))
        std::fprintf(stderr, "high-quality-pen: %dx%d scale=%.3f\n",
                     penW_, penH_, penScale_);
}

void SdlRenderer::penBlendPremult(uint8_t* p, const float rgba[4],
                                  double coverage) {
    double sa = std::clamp(double(rgba[3]) * coverage, 0.0, 1.0);
    if (sa <= 0.0) return;
    if (sa >= 1.0) {
        for (int i = 0; i < 3; ++i)
            p[i] = penTo255(std::clamp(double(rgba[i]), 0.0, 1.0) * 255.0);
        p[3] = 255;
        return;
    }
    double om = 1.0 - sa;
    for (int i = 0; i < 3; ++i)
        p[i] = penTo255(std::clamp(double(rgba[i]), 0.0, 1.0) * sa * 255.0 +
                        p[i] * om);
    p[3] = penTo255(sa * 255.0 + p[3] * om);
}

void SdlRenderer::penBlendPx(int x, int y, const uint8_t c[4]) {
    if (x < 0 || y < 0 || x >= penW_ || y >= penH_) return;
    float rgba[4] = {c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f,
                     c[3] / 255.0f};
    penBlendPremult(&penPx_[(static_cast<size_t>(y) * penW_ + x) * 4], rgba,
                    1.0);
}

// ========================================================== GPU ペン層 ====
// OpenGL レンダラ時のみ: ストロークを quad として頂点バッファに蓄積し、
// フラッシュ時に FBO へ一括描画する。カバレッジはシェーダで
// clamp(radius+0.5-distToSegment) を解析評価（penBlendPremult と同じ式、
// CPU ラスタと同一仕様）。描画はペン層解像度の FBO に蓄積され、
// CPU 側バッファが必要な読者（stageColorAt/penStamp/upload/savePPM）の
// 前で readback する。
#if defined(XYO_PEN_GL)

namespace {

const char* kPenVsCore = R"GLSL(#version 330 core
layout(location=0) in vec2 aPos;    // ペン層 px（y 下向き）
layout(location=1) in vec2 aUV;     // ストローク空間 (u=線分方向, v=垂直) px
layout(location=2) in vec2 aMeta;   // (L, radius)
layout(location=3) in vec4 aColor;  // straight rgba
uniform vec2 uSize;
out vec2 vUV;
out vec2 vMeta;
out vec4 vColor;
void main() {
    gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0,
                       1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0);
    vUV = aUV; vMeta = aMeta; vColor = aColor;
}
)GLSL";

const char* kPenFsCore = R"GLSL(#version 330 core
in vec2 vUV;
in vec2 vMeta;
in vec4 vColor;
out vec4 frag;
void main() {
    float u = clamp(vUV.x, 0.0, vMeta.x);
    float dist = length(vec2(vUV.x - u, vUV.y));
    float cov = clamp(vMeta.y + 0.5 - dist, 0.0, 1.0);
    float sa = clamp(vColor.a, 0.0, 1.0) * cov;
    vec3 c = clamp(vColor.rgb, vec3(0.0), vec3(1.0));
    frag = vec4(c * sa, sa);   // premult
}
)GLSL";

// 互換プロファイル用（GLSL 120）
const char* kPenVsCompat = R"GLSL(#version 120
attribute vec2 aPos;
attribute vec2 aUV;
attribute vec2 aMeta;
attribute vec4 aColor;
uniform vec2 uSize;
varying vec2 vUV;
varying vec2 vMeta;
varying vec4 vColor;
void main() {
    gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0,
                       1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0);
    vUV = aUV; vMeta = aMeta; vColor = aColor;
}
)GLSL";

// Pen stamps use native GL compositing into the persistent pen FBO instead
// of doing per-pixel CPU hit-tests followed by a full framebuffer upload.
// Coordinates match skinPxAt's inverse transform and stage top-left origin.
const char* kStampVsCore = R"GLSL(#version 330 core
uniform vec2 uCanvas;
uniform vec2 uCenter;
uniform vec2 uPivot;
uniform vec2 uSize;
uniform vec2 uRot;
uniform float uScale;
uniform float uFlip;
out vec2 vUV;
void main() {
    int c = gl_VertexID;
    vec2 corner = vec2((c == 1 || c == 4 || c == 5) ? 1.0 : 0.0,
                       (c == 2 || c == 3 || c == 5) ? 1.0 : 0.0);
    vec2 local = (corner * uSize - uPivot) * uScale;
    local.x *= uFlip;
    vec2 at = uCenter + vec2(local.x * uRot.x - local.y * uRot.y,
                             local.x * uRot.y + local.y * uRot.x);
    gl_Position = vec4(2.0 * at.x / uCanvas.x - 1.0,
                       1.0 - 2.0 * at.y / uCanvas.y, 0.0, 1.0);
    vUV = corner;
}
)GLSL";

const char* kStampFsCore = R"GLSL(#version 330 core
uniform sampler2D uSource;
uniform vec2 uSize;
uniform vec4 uFxA;
uniform vec4 uFxB;
in vec2 vUV;
out vec4 outColor;

vec3 stampRgbToHsv(vec3 rgb) {
    float t1x, t1y, t1z, w;
    if (rgb.b > rgb.g) {
        t1x = rgb.b; t1y = rgb.g; t1z = -1.0 / 3.0; w = 2.0 / 3.0;
    } else {
        t1x = rgb.g; t1y = rgb.b; t1z = 0.0; w = -1.0;
    }
    float M, y, z, other;
    if (rgb.r > t1x) {
        M = rgb.r; y = t1y; z = t1z; other = t1x;
    } else {
        M = t1x; y = t1y; z = w; other = rgb.r;
    }
    float C = M - min(y, other);
    return vec3(abs(z + (other - y) / (6.0 * C + 0.001)),
                C / (M + 0.001), M);
}

vec3 stampHsvToRgb(vec3 hsv) {
    vec3 rgb = clamp(vec3(abs(hsv.x * 6.0 - 3.0) - 1.0,
                          2.0 - abs(hsv.x * 6.0 - 2.0),
                          2.0 - abs(hsv.x * 6.0 - 4.0)), 0.0, 1.0);
    float c = hsv.z * hsv.y;
    return rgb * c + hsv.z - c;
}

void main() {
    vec2 uv = vUV;
    if (uFxB.x > 1.0 || uFxA.w > 0.001 || uFxA.z != 0.0 || uFxA.y != 1.0)
        uv = (floor(uv * uSize) + 0.5) / uSize;
    if (uFxB.x > 1.0) uv = fract(uv * uFxB.x);
    if (uFxA.w > 0.001) {
        vec2 cells = uSize / uFxA.w;
        uv = (floor(uv * cells) + 0.5) / cells;
    }
    if (uFxA.z != 0.0) {
        vec2 offset = uv - 0.5;
        float factor = max(1.0 - length(offset) / 0.5, 0.0);
        float angle = uFxA.z * factor * factor;
        float cs = cos(angle), sn = sin(angle);
        uv = vec2(cs * offset.x + sn * offset.y,
                  -sn * offset.x + cs * offset.y) + 0.5;
    }
    if (uFxA.y != 1.0) {
        vec2 v = (uv - 0.5) * 2.0;
        float lengthV = length(v) + 1e-9;
        float radius = pow(min(lengthV, 1.0), uFxA.y) * max(1.0, lengthV);
        uv = 0.5 + 0.5 * radius * v / lengthV;
    }
    vec4 color = texture(uSource, clamp(uv, 0.0, 1.0));
    color.a = floor(clamp(color.a * uFxB.z, 0.0, 1.0) * 255.0 + 0.5) / 255.0;
    if (color.a < (10.0 / 255.0)) discard;
    if (uFxB.w != 0.0) {
        vec3 hsv = stampRgbToHsv(color.rgb);
        if (hsv.z < 0.055) hsv = vec3(0.0, 1.0, 0.055);
        else if (hsv.y < 0.09) hsv = vec3(0.0, 0.09, hsv.z);
        hsv.x = mod(hsv.x + uFxA.x, 1.0);
        color.rgb = stampHsvToRgb(hsv);
    }
    if (uFxB.y != 0.0) color.rgb = clamp(color.rgb + uFxB.y, 0.0, 1.0);
    color.rgb = floor(clamp(color.rgb, 0.0, 1.0) * 255.0 + 0.5) / 255.0;
    outColor = vec4(color.rgb * color.a, color.a);
}
)GLSL";

const char* kPenFsCompat = R"GLSL(#version 120
varying vec2 vUV;
varying vec2 vMeta;
varying vec4 vColor;
void main() {
    float u = clamp(vUV.x, 0.0, vMeta.x);
    float dist = length(vec2(vUV.x - u, vUV.y));
    float cov = clamp(vMeta.y + 0.5 - dist, 0.0, 1.0);
    float sa = clamp(vColor.a, 0.0, 1.0) * cov;
    vec3 c = clamp(vColor.rgb, vec3(0.0), vec3(1.0));
    gl_FragColor = vec4(c * sa, sa);
}
)GLSL";

// per-stroke レコード展開用（GLSL 330 core）。インスタンス属性 10 float:
//   aP0 = (fx0, fy0, fdx, fdy)
//   aP1 = (L, width)
//   aColor = (r, g, b, a)
// 6 頂点は gl_VertexID から生成する。CPU 側のカクテル（nx,ny,m,角）は
// 従来のクアッド生成と同一の式をそのまま VS へ移したもの。
const char* kPenRecVs = R"GLSL(#version 330 core
layout(location=0) in vec4 aP0;
layout(location=1) in vec2 aP1;
layout(location=2) in vec4 aColor;
uniform vec2 uSize;
uniform vec2 uHalf;
uniform float uPenScale;
uniform vec2 uJitter;
out vec2 vUV;
out vec2 vMeta;
out vec4 vColor;
flat out vec4 replayP0;
flat out vec2 replayP1;
flat out vec4 replayColor;
void main() {
    replayP0 = aP0;
    replayP1 = aP1;
    replayColor = aColor;
    float fdx = aP0.z * uPenScale, fdy = aP0.w * uPenScale;
    float L = aP1.x * uPenScale, width = aP1.y * uPenScale;
    float dx = fdx, dy = -fdy;
    const float eps = 1e-3;
    float basisX = (abs(dx) < eps && abs(dy) < eps) ? eps : dx;
    float denom = max(L, eps);
    float nx = basisX / denom, ny = dy / denom;
    float ax = (aP0.x + uHalf.x) * uPenScale;
    float ay = (uHalf.y - aP0.y) * uPenScale;
    float radius = width * 0.5;
    float m = radius + 1.0;
    // 頂点列は CPU 側クアッドと同じ (0,1,2, 2,1,3):
    //   c: 0=(u0,v0) 1=(u1,v0) 2=(u0,v1) 3=(u0,v1) 4=(u1,v0) 5=(u1,v1)
    int c = gl_VertexID % 6;
    float ui = (c == 1 || c == 4 || c == 5) ? 1.0 : 0.0;
    float vj = (c == 2 || c == 3 || c == 5) ? 1.0 : 0.0;
    float u = (ui > 0.5) ? (L + m) : -m;
    float v = (vj > 0.5) ? m : -m;
    vec2 pos = vec2(ax, ay) + u * vec2(nx, ny) + v * vec2(-ny, nx)
             + uJitter;
    gl_Position = vec4(pos.x / uSize.x * 2.0 - 1.0,
                       1.0 - pos.y / uSize.y * 2.0, 0.0, 1.0);
    vUV = vec2(u, v); vMeta = vec2(L, radius); vColor = aColor;
}
)GLSL";

// Experimental Pen-only GLSL 4.00 fragment program. The normal Pen GPU
// renderer remains GLSL 3.30; this replayer computes coverage at actual
// pixel centers, not from interpolated vUV. FP64 arithmetic better matches
// the CPU analytic replay's distance and coverage math. Blending may still
// differ at 8-bit target quantization boundaries.
const char* kPenReplayPreciseFs = R"GLSL(#version 400 core
flat in vec4 replayP0;
flat in vec2 replayP1;
flat in vec4 replayColor;
uniform vec2 uSize;
uniform vec2 uHalf;
uniform float uPenScale;
uniform vec2 uJitter;
out vec4 frag;
void main() {
    double scale = double(uPenScale);
    dvec2 start = dvec2(
        (double(uHalf.x)+double(replayP0.x))*scale + double(uJitter.x),
        (double(uHalf.y)-double(replayP0.y))*scale + double(uJitter.y));
    dvec2 delta = dvec2(double(replayP0.z)*scale,
                        -double(replayP0.w)*scale);
    dvec2 point = dvec2(double(gl_FragCoord.x),
                        double(uSize.y)-double(gl_FragCoord.y));
    double len2 = dot(delta,delta);
    double t = len2 > 1e-12
        ? clamp(dot(point-start,delta)/len2,0.0,1.0) : 0.0;
    double dist = length(point-start-t*delta);
    double radius = double(replayP1.y)*scale*0.5;
    double coverage = clamp(radius+0.5-dist,0.0,1.0);
    double alpha = clamp(double(replayColor.a),0.0,1.0)*coverage;
    vec3 rgb = clamp(replayColor.rgb,vec3(0.0),vec3(1.0));
    frag = vec4(rgb*float(alpha),float(alpha));
}
)GLSL";


// Research-only replay: one fragment per input pixel, all strokes in source
// order, quantizing straight RGBA after EVERY stroke like the CPU replayer.
// This deliberately trades performance for a controlled parity experiment.
// A fullscreen pass avoids blending/ordering differences of the GPU R8 FBO.
const char* kPenReplayQuantizedVs = R"GLSL(#version 430 core
void main() {
    vec2 pos = vec2(gl_VertexID == 1 ? 3.0 : -1.0,
                    gl_VertexID == 2 ? 3.0 : -1.0);
    gl_Position = vec4(pos, 0.0, 1.0);
}
)GLSL";

const char* kPenReplayQuantizedFs = R"GLSL(#version 430 core
layout(std430, binding=7) readonly buffer ReplayStrokeData {
    vec4 records[]; // 3 vec4 per stroke: endpoints, rgba, diameter
};
layout(std430, binding=8) readonly buffer ReplayTileMasks {
    uvec2 tileMasks[]; // two 32-bit source-ordered stroke masks per 16x16 tile
};
uniform int uTiled;
uniform int uTileCols;
uniform vec2 uSize;
uniform vec2 uStage;
uniform vec2 uJitter;
uniform int uCount;
out vec4 frag;
double unit(double x) { return clamp(x, 0.0, 1.0); }
double quantize(double x) {
    return floor(unit(x)*255.0+0.5)/255.0;
}
void main() {
    dvec2 pixel = dvec2(double(gl_FragCoord.x),
                        double(uSize.y)-double(gl_FragCoord.y));
    double sx = double(uSize.x)/double(uStage.x);
    double sy = double(uSize.y)/double(uStage.y);
    double pixelScale = min(sx,sy);
    dvec4 dst = dvec4(0.0);
    uvec2 remaining = uvec2(0u);
    if (uTiled != 0) {
        // Tile indices use the CPU replay's top-left origin.
        ivec2 tile = ivec2(int(gl_FragCoord.x)/16,
                          int(uSize.y-gl_FragCoord.y)/16);
        remaining = tileMasks[tile.y*uTileCols+tile.x];
    }
    for (int iter=0; iter<uCount; ++iter) {
        int i = iter;
        if (uTiled != 0) {
            // Extract the lowest bit first: the CPU's 8-bit rounding makes
            // compositing order observable for translucent strokes.
            if (remaining.x != 0u) {
                i = findLSB(remaining.x);
                remaining.x &= remaining.x-1u;
            } else if (remaining.y != 0u) {
                i = 32+findLSB(remaining.y);
                remaining.y &= remaining.y-1u;
            } else {
                break;
            }
        }
        vec4 xy = records[i*3];
        vec4 color = records[i*3+1];
        double diameter = double(records[i*3+2].x);
        double origin = (diameter == 1.0 || diameter == 3.0) ? 0.5 : 0.0;
        dvec2 a = dvec2((double(uStage.x)*0.5+double(xy.x)+origin)*sx+
                        double(uJitter.x),
                       (double(uStage.y)*0.5-double(xy.y)-origin)*sy+
                        double(uJitter.y));
        dvec2 b = dvec2((double(uStage.x)*0.5+double(xy.z)+origin)*sx+
                        double(uJitter.x),
                       (double(uStage.y)*0.5-double(xy.w)-origin)*sy+
                        double(uJitter.y));
        double support = diameter*pixelScale*0.5+0.5;
        if (pixel.x < min(a.x,b.x)-support ||
            pixel.x > max(a.x,b.x)+support ||
            pixel.y < min(a.y,b.y)-support ||
            pixel.y > max(a.y,b.y)+support)
            continue;
        dvec2 delta = b-a;
        double len2 = dot(delta,delta);
        dvec2 v = pixel-a;
        double t = len2>1e-12 ? clamp(dot(v,delta)/len2,0.0,1.0) : 0.0;
        double dist = length(v-t*delta);
        double sa = unit(double(color.a))*clamp(support-dist,0.0,1.0);
        if (sa<=0.0) continue;
        double previousAlpha = dst.a;
        double nextAlpha = sa+previousAlpha*(1.0-sa);
        // Dynamic indexing into FP64 vectors fails to link on some NVIDIA
        // drivers (C9999 __setVectorIndex). Keep each channel scalar.
        dst.r = quantize((unit(double(color.r))*sa+
                          dst.r*previousAlpha*(1.0-sa))/nextAlpha);
        dst.g = quantize((unit(double(color.g))*sa+
                          dst.g*previousAlpha*(1.0-sa))/nextAlpha);
        dst.b = quantize((unit(double(color.b))*sa+
                          dst.b*previousAlpha*(1.0-sa))/nextAlpha);
        dst.a = quantize(nextAlpha);
    }
    frag=vec4(dst);
}
)GLSL";

GLuint penCompileShader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = GL_FALSE;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "pen shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

} // namespace

bool SdlRenderer::penGpu() const {
    return glPen_ && glPen_->ok;
}

// コンテキスト要求: まず 3.3 core（VAO 必須・GLSL330）、駄目なら
// デフォルトプロファイル（互換・GLSL120・VAO 不要）へフォールバック。
bool SdlRenderer::initGlPen() {
    if (std::getenv("XYO_PEN_CPU") || !window_ || !renderer_) return false;
    SDL_RendererInfo ri{};
    if (SDL_GetRendererInfo(renderer_, &ri) != 0 || !ri.name) return false;
    if (!std::strstr(ri.name, "opengl") &&
        !std::strstr(ri.name, "opengles"))
        return false;
    sdlGlCtx_ = SDL_GL_GetCurrentContext();

    glPen_ = new GlPen();
    GlPen& g = *glPen_;
    const char* interopEnv = std::getenv("XYO_GL_INTEROP");
    const bool wantShared =
        sdlGlCtx_ && !(interopEnv && interopEnv[0] == '0');
    static const struct { int major, minor, profile; } kCtxTries[] = {
#if defined(__APPLE__)
        {4, 1, SDL_GL_CONTEXT_PROFILE_CORE},
        {3, 2, SDL_GL_CONTEXT_PROFILE_CORE},
#else
        {4, 3, SDL_GL_CONTEXT_PROFILE_CORE},   // compute shader 用
        {3, 3, SDL_GL_CONTEXT_PROFILE_CORE},
        {0, 0, 0},   // デフォルト（互換 / ES）
#endif
    };
    auto tryCtx = [&](bool share) -> SDL_GLContext {
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,
                            share ? 1 : 0);
        for (const auto& t : kCtxTries) {
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, t.major);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, t.minor);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, t.profile);
            if (share && sdlGlCtx_)
                SDL_GL_MakeCurrent(window_, sdlGlCtx_);
            SDL_GLContext c = SDL_GL_CreateContext(window_);
            if (c) return c;
        }
        return nullptr;
    };
    if (wantShared) g.ctx = tryCtx(true);
    if (!g.ctx) g.ctx = tryCtx(false);
    SDL_GL_ResetAttributes();
    if (!g.ctx) { delete glPen_; glPen_ = nullptr; return false; }
    if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) {
        SDL_GL_DeleteContext(g.ctx);
        delete glPen_;
        glPen_ = nullptr;
        return false;
    }
    if (wantShared && sdlGlCtx_) {
        GLuint probe = 0;
        glGenTextures(1, &probe);
        if (probe) glBindTexture(GL_TEXTURE_2D, probe);
        if (probe && SDL_GL_MakeCurrent(window_, sdlGlCtx_) == 0) {
            g.shared = glIsTexture(probe) == GL_TRUE;
            SDL_GL_MakeCurrent(window_, g.ctx);
        }
        if (probe) glDeleteTextures(1, &probe);
    }
    if (std::getenv("XYO_DEBUG") || std::getenv("XYO_PENPROF")) {
        const char* ven = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
        const char* ren = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const char* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        std::fprintf(stderr, "GL pen: %s | %s | %s | shared=%d\n",
                     ven ? ven : "?", ren ? ren : "?", ver ? ver : "?",
                     int(g.shared));
    }

    // シェーダ（core 3.3 → 330、その他は 120 を順に試す）
    const char* vsrc[2] = {kPenVsCore, kPenVsCompat};
    const char* fsrc[2] = {kPenFsCore, kPenFsCompat};
    for (int i = 0; i < 2 && !g.prog; ++i) {
        GLuint vs = penCompileShader(GL_VERTEX_SHADER, vsrc[i]);
        GLuint fs = penCompileShader(GL_FRAGMENT_SHADER, fsrc[i]);
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            continue;
        }
        g.prog = glCreateProgram();
        glAttachShader(g.prog, vs);
        glAttachShader(g.prog, fs);
        glBindAttribLocation(g.prog, 0, "aPos");
        glBindAttribLocation(g.prog, 1, "aUV");
        glBindAttribLocation(g.prog, 2, "aMeta");
        glBindAttribLocation(g.prog, 3, "aColor");
        glLinkProgram(g.prog);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = GL_FALSE;
        glGetProgramiv(g.prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[512];
            glGetProgramInfoLog(g.prog, sizeof(log), nullptr, log);
            std::fprintf(stderr, "pen prog: %s\n", log);
            glDeleteProgram(g.prog);
            g.prog = 0;
        }
    }
    auto fail = [&]() -> bool {
        if (g.fbo) glDeleteFramebuffers(1, &g.fbo);
        if (g.tex) glDeleteTextures(1, &g.tex);
        if (g.vbo) glDeleteBuffers(1, &g.vbo);
        if (g.ebo) glDeleteBuffers(1, &g.ebo);
        if (g.vao) glDeleteVertexArrays(1, &g.vao);
        if (g.recProg) glDeleteProgram(g.recProg);
        if (g.recVbo) glDeleteBuffers(1, &g.recVbo);
        if (g.recVao) glDeleteVertexArrays(1, &g.recVao);
        if (g.prog) glDeleteProgram(g.prog);
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        SDL_GL_DeleteContext(glPen_->ctx);
        delete glPen_;
        glPen_ = nullptr;
        return false;
    };
    if (!g.prog) return fail();
    g.uSize = glGetUniformLocation(g.prog, "uSize");

    // FBO + ペン層テクスチャ（CPU バッファと同じ premult RGBA8）
    glGenTextures(1, &g.tex);
    glBindTexture(GL_TEXTURE_2D, g.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, penW_, penH_, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &g.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                         GL_TEXTURE_2D, g.tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) !=
        GL_FRAMEBUFFER_COMPLETE) return fail();

    // ---- SDL テクスチャ直接描画（interop）----
    // SDL_GL_BindTexture で penTex_ の GL テクスチャ名を取り、それを
    // ペン FBO のカラーアタッチメントに差し替える。以降のフラッシュは
    // SDL がそのまま表示するテクスチャへ直接書き込まれるため、
    // 毎フレームの readback + premult→straight 変換 + SDL_UpdateTexture が
    // 不要になる（CPU 読者が現れたときだけ readback する）。
    const char* penInteropEnv = std::getenv("XYO_PEN_INTEROP");
    const bool wantInterop = !(penInteropEnv && penInteropEnv[0] == '0');
    if (wantInterop && g.shared && penTex_ && sdlGlCtx_ &&
        SDL_GL_MakeCurrent(window_, sdlGlCtx_) == 0) {
        GLint prevTex = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
        if (SDL_GL_BindTexture(penTex_, nullptr, nullptr) == 0) {
            GLint id = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
            SDL_GL_UnbindTexture(penTex_);
            glBindTexture(GL_TEXTURE_2D, GLuint(prevTex));
            if (id > 0 && SDL_GL_MakeCurrent(window_, g.ctx) == 0) {
                glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                       GL_TEXTURE_2D, GLuint(id), 0);
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                    GL_FRAMEBUFFER_COMPLETE) {
                    g.upTex = GLuint(id);
                    // ペン層は premultiplied RGBA8。SDL 側の合成を
                    // premultiplied-over に切り替える（straight と解釈すると
                    // 半透明部分が暗くなる）。
                    SDL_BlendMode pm = SDL_ComposeCustomBlendMode(
                        SDL_BLENDFACTOR_ONE,
                        SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                        SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE,
                        SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                        SDL_BLENDOPERATION_ADD);
                    if (pm != SDL_BLENDMODE_INVALID &&
                        SDL_SetTextureBlendMode(penTex_, pm) == 0) {
                        g.interop = true;
                    }
                }
                if (!g.interop) {
                    // 失敗したら元の自前テクスチャへ戻す
                    glFramebufferTexture2D(GL_FRAMEBUFFER,
                                           GL_COLOR_ATTACHMENT0,
                                           GL_TEXTURE_2D, g.tex, 0);
                }
            }
        }
        SDL_GL_MakeCurrent(window_, g.ctx);
    }

    glGenBuffers(1, &g.vbo);
    glGenBuffers(1, &g.ebo);
    if (glGenVertexArrays) {
        glGenVertexArrays(1, &g.vao);
        glBindVertexArray(g.vao);
    }
    glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ebo);
    const GLsizei stride = 10 * sizeof(float);
    const uint8_t* base = nullptr;
    for (int a = 0; a < 4; ++a) {
        glEnableVertexAttribArray(a);
        glVertexAttribPointer(a, a == 3 ? 4 : 2, GL_FLOAT, GL_FALSE,
                              stride, base + (a == 3 ? 6 : a * 2) * 4);
    }
    // ---- per-stroke レコード展開（GL3.3 core のみ）----
    // 1 ストローク 10 float のインスタンス属性から VS が 6 頂点を生成する。
    // per-vertex クアッドより CPU 書き込みと転送が少ない。コンパイルに
    // 失敗したら従来のクアッド経路を使う。
    if (glVertexAttribDivisor && glDrawArraysInstanced) {
        GLuint rvs = penCompileShader(GL_VERTEX_SHADER, kPenRecVs);
        GLuint rfs = penCompileShader(GL_FRAGMENT_SHADER, kPenFsCore);
        if (rvs && rfs) {
            g.recProg = glCreateProgram();
            glAttachShader(g.recProg, rvs);
            glAttachShader(g.recProg, rfs);
            glBindAttribLocation(g.recProg, 0, "aP0");
            glBindAttribLocation(g.recProg, 1, "aP1");
            glBindAttribLocation(g.recProg, 2, "aColor");
            glLinkProgram(g.recProg);
            GLint rok = GL_FALSE;
            glGetProgramiv(g.recProg, GL_LINK_STATUS, &rok);
            if (!rok) {
                glDeleteProgram(g.recProg);
                g.recProg = 0;
            }
        }
        if (rvs) glDeleteShader(rvs);
        if (rfs) glDeleteShader(rfs);
        if (g.recProg) {
            g.recUSize = glGetUniformLocation(g.recProg, "uSize");
            g.recUHalf = glGetUniformLocation(g.recProg, "uHalf");
            g.recUScale = glGetUniformLocation(g.recProg, "uPenScale");
            g.recUJitter = glGetUniformLocation(g.recProg, "uJitter");
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
            // Compile FP64 only on explicit request and leave the persistent
            // Pen 3.30 path unchanged. GL 4.0 may be unavailable: ordinary
            // GPU replay is retained if compilation/link fails.
            const char* precise = std::getenv("XYO_DLSS_PEN_REPLAY_PRECISE");
            if (precise && precise[0] == '1') {
                std::string preciseVs = kPenRecVs;
                const auto pos = preciseVs.find("#version 330 core");
                if (pos != std::string::npos)
                    preciseVs.replace(pos, sizeof("#version 330 core")-1,
                                      "#version 400 core");
                GLuint vs = penCompileShader(GL_VERTEX_SHADER, preciseVs.c_str());
                GLuint fs = penCompileShader(GL_FRAGMENT_SHADER,
                                             kPenReplayPreciseFs);
                if (vs && fs) {
                    GLuint prog = glCreateProgram();
                    glAttachShader(prog, vs);
                    glAttachShader(prog, fs);
                    glBindAttribLocation(prog, 0, "aP0");
                    glBindAttribLocation(prog, 1, "aP1");
                    glBindAttribLocation(prog, 2, "aColor");
                    glLinkProgram(prog);
                    GLint linked = GL_FALSE;
                    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
                    if (linked) {
                        g.replayPreciseProg = prog;
                        g.replayPreciseUSize =
                            glGetUniformLocation(prog, "uSize");
                        g.replayPreciseUHalf =
                            glGetUniformLocation(prog, "uHalf");
                        g.replayPreciseUScale =
                            glGetUniformLocation(prog, "uPenScale");
                        g.replayPreciseUJitter =
                            glGetUniformLocation(prog, "uJitter");
                    } else {
                        if (std::getenv("XYO_DLSS_REAL_DEBUG")) {
                            char log[1024]{};
                            glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
                            std::fprintf(stderr,
                                "[real DLSS] precise Pen shader link: %s\n", log);
                        }
                        glDeleteProgram(prog);
                    }
                }
                if (vs) glDeleteShader(vs);
                if (fs) glDeleteShader(fs);
            }
            // Optional CPU-rounding parity path; requires OpenGL/GLSL 4.3.
            const char* quantized = std::getenv("XYO_DLSS_PEN_REPLAY_QUANTIZED");
            if (quantized && quantized[0] == '1') {
                GLuint vs = penCompileShader(GL_VERTEX_SHADER,
                                            kPenReplayQuantizedVs);
                GLuint fs = penCompileShader(GL_FRAGMENT_SHADER,
                                            kPenReplayQuantizedFs);
                if (vs && fs) {
                    GLuint prog = glCreateProgram();
                    glAttachShader(prog, vs);
                    glAttachShader(prog, fs);
                    glLinkProgram(prog);
                    GLint linked = GL_FALSE;
                    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
                    if (linked) {
                        g.replayQuantizedProg = prog;
                        g.replayQuantizedUSize = glGetUniformLocation(prog,"uSize");
                        g.replayQuantizedUStage = glGetUniformLocation(prog,"uStage");
                        g.replayQuantizedUJitter = glGetUniformLocation(prog,"uJitter");
                        g.replayQuantizedUCount = glGetUniformLocation(prog,"uCount");
                        g.replayQuantizedUTiled = glGetUniformLocation(prog,"uTiled");
                        g.replayQuantizedUTileCols = glGetUniformLocation(prog,"uTileCols");
                        glGenBuffers(1, &g.replayQuantizedSsbo);
                        glGenBuffers(1, &g.replayQuantizedTilesSsbo);
                        if (!g.replayQuantizedSsbo) {
                            glDeleteProgram(prog);
                            g.replayQuantizedProg = 0;
                        }
                    } else {
                        char log[1024]{};
                        glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
                        std::fprintf(stderr,
                            "[real DLSS] quantized Pen shader link failed: %s\n", log);
                        glDeleteProgram(prog);
                    }
                }
                if (vs) glDeleteShader(vs);
                if (fs) glDeleteShader(fs);
                if (std::getenv("XYO_DLSS_REAL_DEBUG"))
                    std::fprintf(stderr,
                        "[real DLSS] quantized Pen init: program=%u buffer=%u\n",
                        g.replayQuantizedProg, g.replayQuantizedSsbo);
            }
#endif
            glGenBuffers(1, &g.recVbo);
            glGenVertexArrays(1, &g.recVao);
            glBindVertexArray(g.recVao);
            glBindBuffer(GL_ARRAY_BUFFER, g.recVbo);
            const GLsizei rstride = 10 * sizeof(float);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, rstride,
                                  reinterpret_cast<const void*>(0));
            glVertexAttribDivisor(0, 1);
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, rstride,
                                  reinterpret_cast<const void*>(16));
            glVertexAttribDivisor(1, 1);
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, rstride,
                                  reinterpret_cast<const void*>(24));
            glVertexAttribDivisor(2, 1);
            glBindVertexArray(0);
            const char* recEnv = std::getenv("XYO_PEN_REC");
            g.useRecords = !(recEnv && recEnv[0] == '0');
            if (std::getenv("XYO_DEBUG"))
                std::fprintf(stderr, "GL pen: records=%d\n",
                             int(g.useRecords));
        }
    }

    glViewport(0, 0, penW_, penH_);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g.ok = true;
    if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    return true;
}

// Fast stamping for a shared OpenGL pen FBO. This writes the same
// premultiplied composited pixels as penBlendPx without transferring the
// pen layer back to CPU.
bool SdlRenderer::penStampGpu(const Drawable& d, const Skin& skin) {
    if (!penGpu() || !glPen_->shared || !sdlGlCtx_ ||
        std::getenv("XYO_PEN_STAMP_CPU")) return false;
    GlPen& g = *glPen_;
    if (!g.stampProg || !g.stampVao) {
        if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) return false;
        GLint version = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &version);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (version < 3 || (version == 3 && minor < 3)) {
            SDL_GL_MakeCurrent(window_, sdlGlCtx_);
            return false;
        }
        if (!g.stampProg) {
            GLuint vs = penCompileShader(GL_VERTEX_SHADER, kStampVsCore);
            GLuint fs = penCompileShader(GL_FRAGMENT_SHADER, kStampFsCore);
            if (vs && fs) {
                GLuint prog = glCreateProgram();
                glAttachShader(prog, vs);
                glAttachShader(prog, fs);
                glLinkProgram(prog);
                GLint linked = 0;
                glGetProgramiv(prog, GL_LINK_STATUS, &linked);
                if (linked) {
                    g.stampProg = prog;
                    glGenVertexArrays(1, &g.stampVao);
                    g.stampCanvas = glGetUniformLocation(prog, "uCanvas");
                    g.stampCenter = glGetUniformLocation(prog, "uCenter");
                    g.stampPivot = glGetUniformLocation(prog, "uPivot");
                    g.stampSize = glGetUniformLocation(prog, "uSize");
                    g.stampRotation = glGetUniformLocation(prog, "uRot");
                    g.stampScale = glGetUniformLocation(prog, "uScale");
                    g.stampFlip = glGetUniformLocation(prog, "uFlip");
                    g.stampSampler = glGetUniformLocation(prog, "uSource");
                    g.stampFxA = glGetUniformLocation(prog, "uFxA");
                    g.stampFxB = glGetUniformLocation(prog, "uFxB");
                } else {
                    if (std::getenv("XYO_DEBUG")) {
                        char log[1024]{};
                        glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
                        std::fprintf(stderr, "GL stamp shader link: %s\n", log);
                    }
                    glDeleteProgram(prog);
                }
            }
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
        }
    }
    if (!g.stampProg || !g.stampVao) {
        SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return false;
    }
    DrawXform f;
    if (!skin.tex || !xformFor(d, skin, f)) {
        SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return false;
    }
    const GraphicEffects& effects = d.target->effects;
    const double rawColor = effects.get("color");
    const float fxColor = static_cast<float>(std::fmod(rawColor / 200.0, 1.0));
    const float fxFisheye = static_cast<float>(
        std::max(0.0, (effects.get("fisheye") + 100.0) / 100.0));
    const float fxWhirl = static_cast<float>(
        -effects.get("whirl") * 3.14159265358979323846 / 180.0);
    const float fxPixelate = static_cast<float>(
        std::abs(effects.get("pixelate")) / 10.0);
    const float fxMosaic = static_cast<float>(std::clamp(
        std::round((std::abs(effects.get("mosaic")) + 10.0) / 10.0),
        1.0, 512.0));
    const float fxBrightness = static_cast<float>(
        std::clamp(effects.get("brightness"), -100.0, 100.0) / 100.0);
    const float fxGhostAlpha = static_cast<float>(
        1.0 - std::clamp(effects.get("ghost"), 0.0, 100.0) / 100.0);
    const bool spatialFx = fxMosaic > 1.0f || fxPixelate > 0.001f ||
                           fxWhirl != 0.0f || fxFisheye != 1.0f;
    if (effects.anyActive() && highQualityPen_ && penScale_ > 1.0) {
        SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return false;
    }
    bool materializeFx = rawColor != 0.0 || fxBrightness != 0.0f || spatialFx;
    SDL_Texture* sourceTex = skin.tex;
    if (materializeFx) {
        if (SDL_GL_MakeCurrent(window_, sdlGlCtx_) != 0) return false;
        if (!gpuEffects_) gpuEffects_ = std::make_unique<GlEffects>();
        Skin* mutSkin = const_cast<Skin*>(&skin);
        if (!mutSkin->gpuStampFxTex) {
            mutSkin->gpuStampFxTex = SDL_CreateTexture(
                renderer_, SDL_PIXELFORMAT_RGBA32,
                SDL_TEXTUREACCESS_TARGET, skin.w, skin.h);
        }
        if (mutSkin->gpuStampFxTex && gpuEffects_->available(renderer_) &&
            gpuEffects_->apply(renderer_, skin.tex, mutSkin->gpuStampFxTex,
                               skin.w, skin.h, effects)) {
            sourceTex = mutSkin->gpuStampFxTex;
        } else {
            materializeFx = false;
        }
    }
    // Before querying SDL's GL handle, finish its queued drawing commands.
    SDL_RenderFlush(renderer_);
    if (SDL_GL_MakeCurrent(window_, sdlGlCtx_) != 0) return false;
    GLfloat uvX = 1.0f, uvY = 1.0f;
    if (SDL_GL_BindTexture(sourceTex, &uvX, &uvY) != 0) return false;
    GLint input = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &input);
    SDL_GL_UnbindTexture(sourceTex);
    if (input <= 0 || uvX != 1.0f || uvY != 1.0f) return false;

    // A point/line may have been queued before the stamp.
    penFlushGpu();
    if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) return false;

    GLint oldTex = 0, oldFilterMin = 0, oldFilterMag = 0;
    GLint oldProgram = 0, oldVao = 0, oldFbo = 0, oldActive = 0;
    GLint oldBlendSrcRgb = 0, oldBlendDstRgb = 0;
    GLint oldBlendSrcAlpha = 0, oldBlendDstAlpha = 0;
    GLint oldViewport[4]{};
    glGetIntegerv(GL_ACTIVE_TEXTURE, &oldActive);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex);
    glGetIntegerv(GL_CURRENT_PROGRAM, &oldProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &oldVao);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
    glGetIntegerv(GL_VIEWPORT, oldViewport);
    const bool blending = glIsEnabled(GL_BLEND);
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    const bool depth = glIsEnabled(GL_DEPTH_TEST);
    glGetIntegerv(GL_BLEND_SRC_RGB, &oldBlendSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &oldBlendDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &oldBlendSrcAlpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &oldBlendDstAlpha);
    glBindTexture(GL_TEXTURE_2D, GLuint(input));
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &oldFilterMin);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &oldFilterMag);
    // In HQ mode a low-resolution costume should interpolate when stamped
    // to the higher resolution pen buffer, instead of becoming blocky.
    const bool sampleLinear = (highQualityPen_ && penScale_ > 1.0) ||
                              (!materializeFx && spatialFx);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    sampleLinear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                    sampleLinear ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, penW_, penH_);
    glEnable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(g.stampProg);
    glBindVertexArray(g.stampVao);
    glUniform1i(g.stampSampler, 0);
    glUniform2f(g.stampCanvas, float(stageW_), float(stageH_));
    glUniform2f(g.stampCenter, float(f.cx), float(f.cy));
    glUniform2f(g.stampPivot, float(skin.rcx * skin.scale),
                float(skin.rcy * skin.scale));
    glUniform2f(g.stampSize, float(skin.w), float(skin.h));
    glUniform2f(g.stampRotation, float(f.cos), float(f.sin));
    glUniform1f(g.stampScale, float(f.k));
    glUniform1f(g.stampFlip, float(f.dirScaleX));
    glUniform4f(g.stampFxA,
                materializeFx ? 0.0f : fxColor,
                materializeFx ? 1.0f : fxFisheye,
                materializeFx ? 0.0f : fxWhirl,
                materializeFx ? 0.0f : fxPixelate);
    glUniform4f(g.stampFxB,
                materializeFx ? 1.0f : fxMosaic,
                materializeFx ? 0.0f : fxBrightness,
                materializeFx ? 1.0f : fxGhostAlpha,
                (!materializeFx && rawColor != 0.0) ? 1.0f : 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    g.fboDirty = true;
    g.sdlTexDirty = true;
    penDirty_ = true;

    glBindVertexArray(oldVao);
    glUseProgram(oldProgram);
    glBindFramebuffer(GL_FRAMEBUFFER, oldFbo);
    glViewport(oldViewport[0], oldViewport[1],
               oldViewport[2], oldViewport[3]);
    glBlendFuncSeparate(oldBlendSrcRgb, oldBlendDstRgb,
                        oldBlendSrcAlpha, oldBlendDstAlpha);
    if (!blending) glDisable(GL_BLEND);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (depth) glEnable(GL_DEPTH_TEST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, oldFilterMin);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, oldFilterMag);
    glBindTexture(GL_TEXTURE_2D, oldTex);
    glActiveTexture(oldActive);
    SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    if (g_penProfOn) ++g_penProf.gpuStamps;
    return true;
}

// ストロークを quad（2 三角形）としてバッチへ積む。
// CPU パスと同じ座標系: A=(ax,ay)、方向 T=(nx,ny)、法線 N=(-ny,nx)。
// Kept separate from quad generation: the record path needs no quad temporaries
// or profiling timer. Both point submission and generic lines use this layout.
inline void SdlRenderer::penAppendRecord(const float rgba[4], float width,
                                         float fx0, float fy0, float fdx,
                                         float fdy, float L) {
    GlPen& g = *glPen_;
    if (g.recLen + 10 > g.recCap) {
        size_t nc = g.recCap ? g.recCap * 2 : (1u << 20);
        g.rec = static_cast<float*>(std::realloc(g.rec, nc * sizeof(float)));
        g.recCap = nc;
    }
    float* p = g.rec + g.recLen;
    p[0] = fx0; p[1] = fy0; p[2] = fdx; p[3] = fdy;
    p[4] = L; p[5] = width;
    p[6] = rgba[0]; p[7] = rgba[1]; p[8] = rgba[2]; p[9] = rgba[3];
    g.recLen += 10;
    ++g.recStrokes;
    ++g_penProf.quads;
    if (g.recStrokes >= 100000u) penFlushGpu();
}

void SdlRenderer::penStrokeGpu(const float rgba[4], float width,
                               float fx0, float fy0, float fdx, float fdy,
                               float L) {
    GlPen& g = *glPen_;
    PenTimer ptimer(&g_penProf.quadMs);
    float dx = fdx, dy = -fdy;
    if (g.useRecords) {
        penAppendRecord(rgba, width, fx0, fy0, fdx, fdy, L);
        return;
    }
    const float eps = 1e-3f;
    float basisX = (std::fabs(dx) < eps && std::fabs(dy) < eps)
                       ? eps : dx;
    float denom = std::max(L, eps);
    float nx = basisX / denom, ny = dy / denom;
    float nn = nx * nx + ny * ny;
    if (!(nn > 0.0f) || !std::isfinite(nn)) return;
    // Keep the fallback quad in physical pen-layer pixels, just like the
    // instanced record shader and CPU raster path.
    L *= float(penScale_);
    width *= float(penScale_);
    float ax = static_cast<float>(stageX(fx0) * penScale_);
    float ay = static_cast<float>(stageY(fy0) * penScale_);
    float radius = width * 0.5f;
    float m = radius + 1.0f;   // cov>0 の半径 r+0.5 + ラスタ余白
    // quad 角: (u,v) ∈ {-m, L+m} × {-m, m} → 位置 A + u*T + v*N
    const float us[2] = {-m, L + m};
    const float vs[2] = {-m, m};
    uint32_t base = static_cast<uint32_t>(g.vLen / 10);
    if (g.vLen + 40 > g.vCap) {
        size_t nc = g.vCap ? g.vCap * 2 : 1 << 20;
        g.v = static_cast<float*>(
            std::realloc(g.v, nc * sizeof(float)));
        g.vCap = nc;
    }
    if (g.ixLen + 6 > g.ixCap) {
        size_t nc = g.ixCap ? g.ixCap * 2 : 1 << 18;
        g.ix = static_cast<uint32_t*>(
            std::realloc(g.ix, nc * sizeof(uint32_t)));
        g.ixCap = nc;
    }
    float* p = g.v + g.vLen;
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            float u = us[i], v = vs[j];
            p[0] = ax + u * nx - v * ny;
            p[1] = ay + u * ny + v * nx;
            p[2] = u; p[3] = v; p[4] = L; p[5] = radius;
            p[6] = rgba[0]; p[7] = rgba[1]; p[8] = rgba[2]; p[9] = rgba[3];
            p += 10;
        }
    g.vLen += 40;
    uint32_t* q = g.ix + g.ixLen;
    q[0] = base;     q[1] = base + 1; q[2] = base + 2;
    q[3] = base + 2; q[4] = base + 1; q[5] = base + 3;
    g.ixLen += 6;
    ++g_penProf.quads;
    // 過剰なバッチ膨張を抑制（~2M 頂点で途中フラッシュ）
    if (g.vLen > 20u * 1000 * 10) penFlushGpu();
}

// バッチを FBO へ描画する（readback なし — GPU 上に保持）。
void SdlRenderer::penFlushGpu() {
    if (!penGpu()) return;
    GlPen& g = *glPen_;
    if (g.vLen == 0 && g.recLen == 0) return;
    PenTimer ptimer(&g_penProf.flushMs, true);
    ++g_penProf.flushes;
    if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) return;
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, penW_, penH_);
    if (g.recLen) {
        // per-stroke レコード経路: 10 float × ストロークを 1 回で描く
        glUseProgram(g.recProg);
        glUniform2f(g.recUSize, float(penW_), float(penH_));
        glUniform2f(g.recUHalf, float(stageW_ / 2), float(stageH_ / 2));
        glUniform1f(g.recUScale, float(penScale_));
        glUniform2f(g.recUJitter, 0.0f, 0.0f);
        glBindBuffer(GL_ARRAY_BUFFER, g.recVbo);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(g.recLen * sizeof(float)),
                     g.rec, GL_STREAM_DRAW);
        if (g.recVao) glBindVertexArray(g.recVao);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6,
                              GLsizei(g.recStrokes));
        g_penProf.records += g.recStrokes;
        g.recLen = 0;
        g.recStrokes = 0;
        g.fboDirty = true;
        g.sdlTexDirty = true;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return;
    }
    glUseProgram(g.prog);
    glUniform2f(g.uSize, float(penW_), float(penH_));
    glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(g.vLen * sizeof(float)),
                 g.v, GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 GLsizeiptr(g.ixLen * sizeof(uint32_t)),
                 g.ix, GL_STREAM_DRAW);
    if (g.vao) glBindVertexArray(g.vao);
    else {
        const GLsizei stride = 10 * sizeof(float);
        const uint8_t* base = nullptr;
        for (int a = 0; a < 4; ++a) {
            glEnableVertexAttribArray(a);
            glVertexAttribPointer(a, a == 3 ? 4 : 2, GL_FLOAT, GL_FALSE,
                                  stride,
                                  base + (a == 3 ? 6 : a * 2) * 4);
        }
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDrawElements(GL_TRIANGLES, GLsizei(g.ixLen), GL_UNSIGNED_INT,
                   nullptr);
    g.vLen = 0;
    g.ixLen = 0;
    g.fboDirty = true;
    g.sdlTexDirty = true;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
}

#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
// GPU-only display layer for known Pen strokes. It uses the existing
// instanced capsule shaders without writing a single pixel to the persistent
// Pen FBO. The output SDL texture is a shared GL render target.
bool SdlRenderer::penReplayOnGpu(int width, int height,
                                 float jitterX, float jitterY) {
    if (!penGpu() || !glPen_->shared || !sdlGlCtx_ ||
        !glPen_->recProg || !glPen_->recVao || !glPen_->recVbo ||
        width <= 0 || height <= 0 || width > 1024 || height > 1024 ||
        size_t(width)*height > 1024u*1024u ||
        dlssPenReplayStrokes_.empty() ||
        dlssPenReplayStrokes_.size() > render::kDlssPenReplayMaxStrokes ||
        !render::dlssPenReplayWithinBudget(
            dlssPenReplayStrokes_, stageW_, stageH_,
            width, height, jitterX, jitterY))
        return false;
    const float scale = float(width) / stageW_;
    if (!std::isfinite(scale) || scale <= 0 ||
        std::abs(float(height)/stageH_ - scale) > 0.001f)
        return false;

    // Reuse the exact record format and GL shader of the normal GPU pen
    // path, but with a separately owned render-target texture.
    const char* quantizedFlag = std::getenv("XYO_DLSS_PEN_REPLAY_QUANTIZED");
    const bool quantizedRequested = quantizedFlag && quantizedFlag[0] == '1';
    const bool quantizedReplay = glPen_->replayQuantizedProg &&
        glPen_->replayQuantizedSsbo && dlssPenReplayStrokes_.size() <= 64;
    // This mode requests CPU-equivalent quantization. If the GPU precision
    // path is unavailable, do not silently downgrade to a different raster
    // and alpha blending algorithm: the caller can use CPU analytic replay.
    if (quantizedRequested && !quantizedReplay)
        return false;
    const char* tiledFlag = std::getenv("XYO_DLSS_PEN_REPLAY_TILED");
    const bool tiledReplay = quantizedReplay && tiledFlag && tiledFlag[0] == '1';
    if (tiledReplay && !glPen_->replayQuantizedTilesSsbo)
        return false;
    // The quantized path is a fullscreen fragment shader by design, but
    // only the union of all capsule supports can contain nonzero output.
    // Restrict fragment invocations to that conservative rectangle.
    // Bounds use CPU replay's top-left coordinate convention.
    std::array<int,4> quantizedBounds{width, height, 0, 0}; // left, top, right, bottom
    constexpr int kReplayTileSize = 16;
    const int replayTileCols = (width+kReplayTileSize-1)/kReplayTileSize;
    const int replayTileRows = (height+kReplayTileSize-1)/kReplayTileSize;
    std::vector<uint32_t> quantizedTileMasks;
    if (tiledReplay)
        quantizedTileMasks.resize(size_t(replayTileCols)*replayTileRows*2, 0);
    if (quantizedReplay) {
        const double sx = double(width)/stageW_;
        const double sy = double(height)/stageH_;
        const double radiusScale = std::min(sx, sy);
        const auto coord = [](double x, int limit, bool upper) {
            x = std::clamp(x, -1e6, 1e6);
            return std::clamp(int(upper ? std::ceil(x) : std::floor(x)),
                              0, limit);
        };
        for (size_t i=0; i<dlssPenReplayStrokes_.size(); ++i) {
            const auto& stroke = dlssPenReplayStrokes_[i];
            const double origin =
                (stroke.diameter == 1 || stroke.diameter == 3) ? 0.5 : 0.0;
            const double ax=(stageW_*0.5+double(stroke.x0)+origin)*sx+jitterX;
            const double bx=(stageW_*0.5+double(stroke.x1)+origin)*sx+jitterX;
            const double ay=(stageH_*0.5-double(stroke.y0)-origin)*sy+jitterY;
            const double by=(stageH_*0.5-double(stroke.y1)-origin)*sy+jitterY;
            const double support=double(stroke.diameter)*radiusScale*0.5+0.5;
            const int x0=coord(std::min(ax,bx)-support-2.0,width,false);
            const int y0=coord(std::min(ay,by)-support-2.0,height,false);
            const int x1=coord(std::max(ax,bx)+support+2.0,width,true);
            const int y1=coord(std::max(ay,by)+support+2.0,height,true);
            quantizedBounds[0] = std::min(quantizedBounds[0],x0);
            quantizedBounds[1] = std::min(quantizedBounds[1],y0);
            quantizedBounds[2] = std::max(quantizedBounds[2],x1);
            quantizedBounds[3] = std::max(quantizedBounds[3],y1);
            if (tiledReplay && x1>x0 && y1>y0) {
                const uint32_t bit = uint32_t(1) << (i%32);
                for (int ty=y0/kReplayTileSize;
                     ty<=(y1-1)/kReplayTileSize; ++ty) {
                    for (int tx=x0/kReplayTileSize;
                         tx<=(x1-1)/kReplayTileSize; ++tx) {
                        const size_t index =
                            (size_t(ty)*replayTileCols+tx)*2+(i/32);
                        quantizedTileMasks[index] |= bit;
                    }
                }
            }
        }
        // In tiled mode, each tile visits only source-ordered strokes whose
        // conservative AABB overlaps it. Without tiling the full list runs.
        const uint64_t boundW =
            uint64_t(std::max(0,quantizedBounds[2]-quantizedBounds[0]));
        const uint64_t boundH =
            uint64_t(std::max(0,quantizedBounds[3]-quantizedBounds[1]));
        constexpr uint64_t kMaxQuantizedFragmentVisits = 4'000'000;
        uint64_t work = boundW*boundH*dlssPenReplayStrokes_.size();
        if (tiledReplay) {
            work = 0;
            for (uint32_t mask : quantizedTileMasks)
                work += uint64_t(__builtin_popcount(mask))*
                        kReplayTileSize*kReplayTileSize;
        }
        if (work > kMaxQuantizedFragmentVisits) {
            if (std::getenv("XYO_DLSS_REAL_DEBUG")) {
                std::fprintf(stderr,
                    "[real DLSS] GPU Pen quantized work budget exceeded; "
                    "falling back to CPU analytic replay\n");
            }
            return false;
        }
    }
    std::vector<float> records;
    records.reserve(dlssPenReplayStrokes_.size() * 10);
    std::vector<float> quantizedRecords;
    if (quantizedReplay)
        quantizedRecords.reserve(dlssPenReplayStrokes_.size() * 12);
    for (const auto& stroke : dlssPenReplayStrokes_) {
        const float d = stroke.diameter;
        if (!std::isfinite(d) || d <= 0 || d > 4096 ||
            !std::isfinite(stroke.x0) || !std::isfinite(stroke.y0) ||
            !std::isfinite(stroke.x1) || !std::isfinite(stroke.y1))
            return false;
        bool colorOk = true;
        for (float color : stroke.rgba)
            colorOk &= std::isfinite(color);
        if (!colorOk) return false;
        const float origin = (d == 1 || d == 3) ? 0.5f : 0.0f;
        const float dx = stroke.x1 - stroke.x0;
        const float dy = stroke.y1 - stroke.y0;
        const float length = std::hypot(dx, dy);
        if (!std::isfinite(length)) return false;
        records.insert(records.end(), {
            stroke.x0 + origin, stroke.y0 + origin, dx, dy, length, d,
            stroke.rgba[0], stroke.rgba[1],
            stroke.rgba[2], stroke.rgba[3]
        });
        if (quantizedReplay)
            quantizedRecords.insert(quantizedRecords.end(), {
                stroke.x0, stroke.y0, stroke.x1, stroke.y1,
                stroke.rgba[0], stroke.rgba[1], stroke.rgba[2], stroke.rgba[3],
                stroke.diameter, 0, 0, 0
            });
    }
    if (SDL_RenderFlush(renderer_) != 0 ||
        SDL_GL_MakeCurrent(window_, sdlGlCtx_) != 0)
        return false;

    if (dlssPenReplayGpuTex_ &&
        (dlssPenReplayGpuW_ != width || dlssPenReplayGpuH_ != height)) {
        SDL_DestroyTexture(dlssPenReplayGpuTex_);
        dlssPenReplayGpuTex_ = nullptr;
    }
    if (!dlssPenReplayGpuTex_) {
        dlssPenReplayGpuTex_ = SDL_CreateTexture(
            renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
            width, height);
        if (!dlssPenReplayGpuTex_) return false;
        dlssPenReplayGpuW_ = width;
        dlssPenReplayGpuH_ = height;
        // GL pen writes premultiplied colors, so SDL must blend premult,
        // not the straight alpha blend used for CPU replay.
        SDL_BlendMode blend = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD,
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD);
        if (blend == SDL_BLENDMODE_INVALID ||
            SDL_SetTextureBlendMode(dlssPenReplayGpuTex_, blend) != 0)
            return false;
    }
    // The quantized shader writes CPU-style straight RGBA; normal shader
    // writes premultiplied RGBA. SDL's final composition must match each.
    SDL_BlendMode replayBlend = quantizedReplay ? SDL_BLENDMODE_BLEND :
        SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD,
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD);
    if (replayBlend == SDL_BLENDMODE_INVALID ||
        SDL_SetTextureBlendMode(dlssPenReplayGpuTex_, replayBlend) != 0)
        return false;
    if (SDL_GL_BindTexture(dlssPenReplayGpuTex_, nullptr, nullptr) != 0)
        return false;
    GLint textureName = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &textureName);
    SDL_GL_UnbindTexture(dlssPenReplayGpuTex_);
    if (textureName <= 0) return false;

    GlPen& g = *glPen_;
    if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) return false;
    if (!g.replayFbo)
        glGenFramebuffers(1, &g.replayFbo);
    if (!g.replayFbo) {
        SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return false;
    }
    GLint previousFbo = 0, previousProgram = 0, previousVao = 0;
    GLint previousViewport[4]{};
    GLint previousScissorBox[4]{};
    glGetIntegerv(GL_SCISSOR_BOX, previousScissorBox);
    GLint oldBlendSource = 0, oldBlendTarget = 0;
    GLint oldAlphaSource = 0, oldAlphaTarget = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &previousProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVao);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    glGetIntegerv(GL_BLEND_SRC_RGB, &oldBlendSource);
    glGetIntegerv(GL_BLEND_DST_RGB, &oldBlendTarget);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &oldAlphaSource);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &oldAlphaTarget);
    const bool wasBlending = glIsEnabled(GL_BLEND);
    const bool wasScissor = glIsEnabled(GL_SCISSOR_TEST);
    const bool wasDepth = glIsEnabled(GL_DEPTH_TEST);
    const bool wasCulling = glIsEnabled(GL_CULL_FACE);
    const bool wasStencil = glIsEnabled(GL_STENCIL_TEST);
    GLfloat oldClearColor[4]{};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, oldClearColor);

    glBindFramebuffer(GL_FRAMEBUFFER, g.replayFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, GLuint(textureName), 0);
    const bool complete =
        glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    GLsync replayFence = nullptr;
    static const bool fenceSyncRequested = [] {
        const char* flag = std::getenv("XYO_DLSS_PEN_REPLAY_SYNC");
        return flag && std::strcmp(flag, "fence") == 0;
    }();
    if (complete) {
        glViewport(0, 0, width, height);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_STENCIL_TEST);
        glClearColor(0,0,0,0);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        const bool preciseReplay = g.replayPreciseProg != 0;
        if (quantizedReplay) {
            glDisable(GL_BLEND);
            glUseProgram(g.replayQuantizedProg);
            glUniform2f(g.replayQuantizedUSize, float(width),float(height));
            glUniform2f(g.replayQuantizedUStage,float(stageW_),float(stageH_));
            glUniform2f(g.replayQuantizedUJitter,jitterX,jitterY);
            glUniform1i(g.replayQuantizedUCount,
                        GLint(dlssPenReplayStrokes_.size()));
            glUniform1i(g.replayQuantizedUTiled, tiledReplay ? 1 : 0);
            glUniform1i(g.replayQuantizedUTileCols, replayTileCols);
            // Restore both the indexed SSBO slot and the ordinary target
            // binding; the context is also used by normal Pen rendering.
            GLint previousSsbo = 0, previousSsbo7 = 0, previousSsbo8 = 0;
            glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &previousSsbo);
            glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING,7,&previousSsbo7);
            glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING,8,&previousSsbo8);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER,g.replayQuantizedSsbo);
            glBufferData(GL_SHADER_STORAGE_BUFFER,
                         GLsizeiptr(quantizedRecords.size()*sizeof(float)),
                         quantizedRecords.data(),GL_STREAM_DRAW);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER,7,g.replayQuantizedSsbo);
            if (tiledReplay) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER,g.replayQuantizedTilesSsbo);
                glBufferData(GL_SHADER_STORAGE_BUFFER,
                             GLsizeiptr(quantizedTileMasks.size()*sizeof(uint32_t)),
                             quantizedTileMasks.data(),GL_STREAM_DRAW);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER,8,g.replayQuantizedTilesSsbo);
            }
            glBindVertexArray(g.recVao);
            // Disable only for controlled CPU-quantized GPU benchmarks.
            // Normal quantized replay always uses the conservative union.
            const char* scissorFlag =
                std::getenv("XYO_DLSS_PEN_REPLAY_SCISSOR");
            const bool useScissor = !scissorFlag || scissorFlag[0] != '0';
            if (!useScissor) {
                glDrawArrays(GL_TRIANGLES,0,3);
            } else if (quantizedBounds[2] > quantizedBounds[0] &&
                       quantizedBounds[3] > quantizedBounds[1]) {
                glEnable(GL_SCISSOR_TEST);
                glScissor(quantizedBounds[0],height-quantizedBounds[3],
                          quantizedBounds[2]-quantizedBounds[0],
                          quantizedBounds[3]-quantizedBounds[1]);
                glDrawArrays(GL_TRIANGLES,0,3);
                glDisable(GL_SCISSOR_TEST);
            }
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER,7,GLuint(previousSsbo7));
            if (tiledReplay)
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER,8,GLuint(previousSsbo8));
            glBindBuffer(GL_SHADER_STORAGE_BUFFER,GLuint(previousSsbo));
            glEnable(GL_BLEND);
        } else {
            glUseProgram(preciseReplay ? g.replayPreciseProg : g.recProg);
            glUniform2f(preciseReplay ? g.replayPreciseUSize : g.recUSize,
                        float(width), float(height));
            glUniform2f(preciseReplay ? g.replayPreciseUHalf : g.recUHalf,
                        float(stageW_)*0.5f, float(stageH_)*0.5f);
            glUniform1f(preciseReplay ? g.replayPreciseUScale : g.recUScale,
                        scale);
            const GLint jitterUniform = preciseReplay
                ? g.replayPreciseUJitter : g.recUJitter;
            glUniform2f(jitterUniform, jitterX, jitterY);
            glBindVertexArray(g.recVao);
            glBindBuffer(GL_ARRAY_BUFFER, g.recVbo);
            glBufferData(GL_ARRAY_BUFFER,
                         GLsizeiptr(records.size()*sizeof(float)),
                         records.data(), GL_STREAM_DRAW);
            glDrawArraysInstanced(GL_TRIANGLES, 0, 6,
                                 GLsizei(dlssPenReplayStrokes_.size()));
            // The normal pen path must not inherit experimental jitter.
            glUniform2f(jitterUniform, 0.0f, 0.0f);
        }
        if (std::getenv("XYO_DLSS_REAL_DEBUG")) {
            static bool loggedReplay = false;
            if (!loggedReplay) {
                loggedReplay = true;
                if (tiledReplay)
                    std::fprintf(stderr,
                        "[real DLSS] GPU Pen quantized tiled16 active\n");
                std::fprintf(stderr,"[real DLSS] GPU Pen coverage shader: %s\n",
                    quantizedReplay ? "FP64 CPU-quantized" :
                    preciseReplay ? "FP64 per-pixel" : "regular interpolated");
            }
        }
        // The SDL consumer uses a different shared GL context. Instead of
        // blocking the CPU on every queued command, an optional shared
        // GLsync fence lets SDL's context wait on the GPU for this specific
        // pen draw. glFlush is necessary: the producing context otherwise
        // need not submit the fence for the consumer to observe.
        // Default remains glFinish until tested on a wide range of drivers.
        if (fenceSyncRequested && glFenceSync && glWaitSync && glDeleteSync) {
            replayFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            if (replayFence) glFlush();
            else glFinish();
        } else {
            glFinish();
        }
    }
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(previousFbo));
    glUseProgram(GLuint(previousProgram));
    glBindVertexArray(GLuint(previousVao));
    glViewport(previousViewport[0], previousViewport[1],
               previousViewport[2], previousViewport[3]);
    glScissor(previousScissorBox[0], previousScissorBox[1],
              previousScissorBox[2], previousScissorBox[3]);
    glBlendFuncSeparate(GLenum(oldBlendSource), GLenum(oldBlendTarget),
                        GLenum(oldAlphaSource), GLenum(oldAlphaTarget));
    if (!wasBlending) glDisable(GL_BLEND);
    if (wasScissor) glEnable(GL_SCISSOR_TEST);
    if (wasDepth) glEnable(GL_DEPTH_TEST);
    if (wasCulling) glEnable(GL_CULL_FACE);
    if (wasStencil) glEnable(GL_STENCIL_TEST);
    glClearColor(oldClearColor[0], oldClearColor[1],
                 oldClearColor[2], oldClearColor[3]);
    const bool restored = SDL_GL_MakeCurrent(window_, sdlGlCtx_) == 0;
    if (replayFence) {
        if (restored) {
            // Server-side wait in the consuming context; this orders SDL's
            // subsequent texture sampling without waiting on the CPU.
            glWaitSync(replayFence, 0, GL_TIMEOUT_IGNORED);
        } else {
            // A GLsync is shared between contexts; clean it up via the
            // producer when we cannot make SDL's context current.
            SDL_GL_MakeCurrent(window_, g.ctx);
            glFinish();
        }
        glDeleteSync(replayFence);
    }
    if (complete && restored && std::getenv("XYO_DLSS_REAL_DEBUG")) {
        static bool reportedSync = false;
        if (!reportedSync) {
            reportedSync = true;
            std::fprintf(stderr,
                "[real DLSS] GPU pen replay sync: %s\n",
                replayFence ? "shared GL fence" : "glFinish");
        }
    }
    return restored && complete;
}
#endif

// FBO を penPx_ へ readback する（fboDirty 時のみ）。
// GL の readback は下→上なので行を反転して CPU バッファへ。
void SdlRenderer::penSyncCpu(bool forceReadback) {
    if (!penGpu()) { penFlushCpuBatch(); return; }
    GlPen& g = *glPen_;
    penFlushGpu();
    if (!g.fboDirty && !forceReadback) return;
    PenTimer ptimer(&g_penProf.readbackMs, true);
    ++g_penProf.readbacks;
    if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) return;
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    const size_t row = static_cast<size_t>(penW_) * 4;
    if (g.readback.size() != row * penH_) g.readback.resize(row * penH_);
    glReadPixels(0, 0, penW_, penH_, GL_RGBA, GL_UNSIGNED_BYTE,
                 g.readback.data());
    for (int y = 0; y < penH_; ++y)
        std::memcpy(&penPx_[static_cast<size_t>(penH_ - 1 - y) * row],
                    &g.readback[static_cast<size_t>(y) * row], row);
    g.fboDirty = false;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    penDirty_ = true;
}

#if !defined(__APPLE__)
// ===================================================== GPU 並列 VM ======
// src/gpu/gpu_isa.hpp の ISA を解釈する compute shader。
// 1 反復 = 1 レーン（gl_GlobalInvocationID.x）として本体を実行し、
// ストロークを (vec4×3) レコードとして SSBO に吐く。
// その後 record-draw プログラムがレコードをクアッド展開してペン FBO へ
// 描画する（レーン順 = 直列順序と一致）。
namespace {

// VM compute shader: shared with the Vulkan executor and embedded from
// src/gpu/shaders/gpu_vm.comp at build time (binary64 VM).
const char* kGpuVmSrc =
#include "gpu_vm_gl_src.inc"
    ;

// レコード → クアッド展開 VS（SSBO から直接読み、頂点属性なし）。
// gl_VertexID: rec = vi/6（レーン×maxPerLane のスライス）、
// 角は {0,1,2,2,1,3} の三角形順（CPU バッチと同一レイアウト）。
const char* kGpuRecVs = R"GLSL(#version 430 core
layout(std430, binding=2) readonly buffer R { vec4 recs[]; };
layout(std430, binding=3) readonly buffer N { uint cnts[]; };
layout(std430, binding=6) readonly buffer I { uvec2 ids[]; };
uniform vec2 uSize;
uniform vec2 uHalf;
uniform float uScale;
uniform uint uMaxPerLane;
uniform bool uOrdered;
out vec2 vUV;
out vec2 vMeta;
out vec4 vColor;
void main() {
    uint vi = uint(gl_VertexID);
    uint rec = vi / 6u;
    const int cm[6] = int[6](0, 1, 2, 2, 1, 3);
    int vert = cm[vi % 6u];
    uint lane, slot;
    if (uOrdered) {
        // 逐次順に compact 化された draw-id (stroke, lane) → lane-major
        // レコード位置へ写像
        uvec2 oid = ids[rec];
        lane = oid.y;
        slot = oid.x;
    } else {
        lane = rec / uMaxPerLane;
        slot = rec % uMaxPerLane;
    }
    if (slot >= cnts[lane]) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        vUV = vec2(0.0); vMeta = vec2(0.0); vColor = vec4(0.0);
        return;
    }
    uint rec3 = (lane * uMaxPerLane + slot) * 3u;
    vec4 g = recs[rec3];
    vec4 m = recs[rec3 + 1u];
    float a = recs[rec3 + 2u].x;
    float d = m.x;
    float off = (d == 1.0 || d == 3.0) ? 0.5 : 0.0;
    float ax = (g.x + off + uHalf.x) * uScale;
    float ay = (uHalf.y - (g.y + off)) * uScale;
    float fdx = (g.z - g.x) * uScale;
    float fdy = (g.w - g.y) * uScale;
    float dx = fdx, dy = -fdy;
    float L = length(vec2(fdx, fdy));
    float eps = 1e-3;
    float basisX = (abs(dx) < eps && abs(dy) < eps) ? eps : dx;
    float denom = max(L, eps);
    vec2 n = vec2(basisX / denom, dy / denom);
    float radius = d * 0.5;
    float mm = radius + 1.0;
    int i = vert & 1, j = vert >> 1;
    float u = i == 0 ? -mm : L + mm;
    float v = j == 0 ? -mm : mm;
    vec2 pos = vec2(ax, ay) + u * n + v * vec2(-n.y, n.x);
    gl_Position = vec4(pos.x / uSize.x * 2.0 - 1.0,
                       1.0 - pos.y / uSize.y * 2.0, 0.0, 1.0);
    vUV = vec2(u, v);
    vMeta = vec2(L, radius);
    vColor = vec4(m.y, m.z, m.w, a);
}
)GLSL";

const char* kGpuRecFs = R"GLSL(#version 430 core
in vec2 vUV;
in vec2 vMeta;
in vec4 vColor;
out vec4 frag;
void main() {
    float u = clamp(vUV.x, 0.0, vMeta.x);
    float dist = length(vec2(vUV.x - u, vUV.y));
    float cov = clamp(vMeta.y + 0.5 - dist, 0.0, 1.0);
    float sa = clamp(vColor.a, 0.0, 1.0) * cov;
    vec3 c = clamp(vColor.rgb, vec3(0.0), vec3(1.0));
    frag = vec4(c * sa, sa);
}
)GLSL";

// レーン major のレコードを逐次実行順（lane, stroke の 64bit 論理順序
// id 昇順 — 自然に lane-major なので一般ソート不要）に compact な
// draw-id stream へ並べる。1 レーン = 1 呼出しで ids[off+stroke] に
// uvec2(stroke, lane) を書く（GPU→CPU readback なし）。
const char* kGpuOrdSrc = R"GLSL(#version 430 core
layout(local_size_x=64) in;
layout(std430, binding=3) readonly buffer N { uint cnts[]; };
layout(std430, binding=7) readonly buffer F { uint offs[]; };
layout(std430, binding=6) writeonly buffer I { uvec2 ids[]; };
uniform uint uLanes;
void main() {
    uint lane = gl_GlobalInvocationID.x;
    if (lane >= uLanes) return;
    uint n = cnts[lane] & 0x7FFFFFFFu;
    uint o = offs[lane];
    for (uint k = 0u; k < n; ++k) ids[o + k] = uvec2(k, lane);
}
)GLSL";

GLuint gpuCompile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = GL_FALSE;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "gpu shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}
GLuint gpuLink(GLuint s) {
    GLuint p = glCreateProgram();
    glAttachShader(p, s);
    glLinkProgram(p);
    GLint ok = GL_FALSE;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "gpu link: %s\n", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

} // namespace

bool SdlRenderer::gpuComputeAllowed() {
    if (gpuSwState_ == 2) return false;
    if (gpuSwState_ == 1) return true;
    if (!glPen_ || !glPen_->ctx) return true;   // 初回 init 時に判定
    if (SDL_GL_MakeCurrent(window_, glPen_->ctx) != 0) return true;
    if (const char* gr = reinterpret_cast<const char*>(
            glGetString(GL_RENDERER))) {
        std::string rn = gr;
        for (char& ch : rn)
            ch = char(std::tolower(static_cast<unsigned char>(ch)));
        const bool software =
            rn.find("llvmpipe") != std::string::npos ||
            rn.find("softpipe") != std::string::npos ||
            rn.find("swrast") != std::string::npos ||
            rn.find("swiftshader") != std::string::npos ||
            rn.find("software") != std::string::npos ||
            rn.find("basic render") != std::string::npos;
        auto envOn = [](const char* name) {
            const char* e = std::getenv(name);
            return e && e[0] && e[0] != '0';
        };
        const bool force = envOn("XYO_GPU_SOFTWARE") ||
                           envOn("XYO_GPU_FORCE") || envOn("XYO_TEST_GPU");
        if (software && !force) {
            gpuSwState_ = 2;
            if (std::getenv("XYO_GPU_DEBUG"))
                std::fprintf(stderr,
                             "gpu exec: software OpenGL (%s); CPU fallback "
                             "(set XYO_GPU_SOFTWARE=1 to force)\n",
                             gr);
        } else {
            gpuSwState_ = 1;
        }
    } else {
        gpuSwState_ = 1;
    }
    if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    return gpuSwState_ != 2;
}

bool SdlRenderer::initGlCompute() {
    glComp_ = new GlCompute();
    GlCompute& c = *glComp_;
    if (SDL_GL_MakeCurrent(window_, glPen_->ctx) != 0) return false;
    if (std::getenv("XYO_GPU_DEBUG")) {
        const char* gr = reinterpret_cast<const char*>(
            glGetString(GL_RENDERER));
        std::fprintf(stderr, "gpu exec: GL_RENDERER=%s\n",
                     gr ? gr : "(null)");
    }
    // GL 4.3+ 必須（compute shader + SSBO）
    GLint maj = 0, mnr = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &maj);
    glGetIntegerv(GL_MINOR_VERSION, &mnr);
    if (maj < 4 || (maj == 4 && mnr < 3) || !glDispatchCompute) {
        if (std::getenv("XYO_DEBUG"))
            std::fprintf(stderr, "gpu exec: GL %d.%d < 4.3\n", maj, mnr);
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return false;
    }
    // ソフトウェア OpenGL（llvmpipe / softpipe / swrast 等）は CPU JIT より
    // 桁違いに遅いので、明示的な強制指定がない限り GPU VM を使わない。
    if (!gpuComputeAllowed()) {
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return false;
    }
    GLuint s = gpuCompile(GL_COMPUTE_SHADER, kGpuVmSrc);
    if (s) {
        c.cs = gpuLink(s);
        glDeleteShader(s);
    }
    GLuint vs = gpuCompile(GL_VERTEX_SHADER, kGpuRecVs);
    GLuint fs = gpuCompile(GL_FRAGMENT_SHADER, kGpuRecFs);
    if (vs && fs) {
        c.rp = glCreateProgram();
        glAttachShader(c.rp, vs);
        glAttachShader(c.rp, fs);
        glLinkProgram(c.rp);
        GLint ok = GL_FALSE;
        glGetProgramiv(c.rp, GL_LINK_STATUS, &ok);
        if (!ok) { glDeleteProgram(c.rp); c.rp = 0; }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    GLuint os = gpuCompile(GL_COMPUTE_SHADER, kGpuOrdSrc);
    if (os) {
        c.ordCs = gpuLink(os);
        glDeleteShader(os);
    }
    if (!c.cs || !c.rp || !c.ordCs) {
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        return false;
    }
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &c.ssboMax);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &c.maxGroupsX);
    c.uSize = glGetUniformLocation(c.rp, "uSize");
    c.uHalf = glGetUniformLocation(c.rp, "uHalf");
    c.uScale = glGetUniformLocation(c.rp, "uScale");
    c.uMax = glGetUniformLocation(c.rp, "uMaxPerLane");
    c.uOrd = glGetUniformLocation(c.rp, "uOrdered");
    c.ordULanes = glGetUniformLocation(c.ordCs, "uLanes");
    glGenBuffers(1, &c.paramsB);
    glGenBuffers(1, &c.globalsB);
    glGenBuffers(1, &c.codeB);
    glGenBuffers(1, &c.constsB);
    glGenBuffers(1, &c.listsB);
    glGenBuffers(1, &c.privB);
    glGenBuffers(1, &c.poutB);
    glGenBuffers(1, &c.recsB);
    glGenBuffers(1, &c.cntsB);
    glGenBuffers(1, &c.loutB);
    glGenBuffers(1, &c.idsB);
    glGenBuffers(1, &c.offsB);
    if (glGenVertexArrays) {
        glGenVertexArrays(1, &c.vao);
    }
    c.ok = true;
    if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    return true;
}

bool SdlRenderer::gpuExecParallel(gpu::ExecRequest& req) {
    gpuLastChunks_ = 0;
    req.executed = false;
    req.laneOut = nullptr;
    req.overflow = false;
    req.nRecords = 0;
    if (std::getenv("XYO_PEN_CPU")) return false;
    if (!gpuComputeAllowed()) return false;

    // ---- 要求検証（GPU 確保・dispatch の前に全て拒否）----
    if (!req.code || req.codeLen == 0 || (req.codeLen & 1) ||
        req.codeLen > 2u * 65536u) return false;
    if (req.nSlots > 256 || req.nWb > 256) return false;
    if (req.lanes > (1u << 24) || req.maxPerLane > 2048) return false;
    {
        std::string vw;
        if (!gpu::validateBytecode(req.code, req.codeLen / 2, req.nSlots,
                                   req.nGlobals, req.nWb, &vw,
                                   req.nConstants, req.nReadLists,
                                   req.nWriteLists)) {
            if (std::getenv("XYO_GPU_DEBUG"))
                std::fprintf(stderr, "gpu exec: bytecode rejected: %s\n",
                             vw.c_str());
            return false;
        }
    }
    if (req.nConstants > 65536) return false;
    if (req.nConstants && !req.constants) return false;
    if (req.nReadLists > 128) return false;
    if (req.nReadLists) {
        if (!req.listOffsets) return false;
        for (uint32_t i = 0; i <= req.nReadLists; ++i)
            if (req.listOffsets[i] > req.nListItems ||
                (i && req.listOffsets[i] < req.listOffsets[i - 1]))
                return false;
    }
    if (req.nReadLists && req.nListItems && !req.listItems) return false;
    if (req.maxListEvents > 2048) return false;
    if (req.maxListEvents && !req.nWriteLists) return false;
    if (req.nPrivateLists > gpu::kMaxPrivateLists) return false;
    if (req.nSnapshotRW > gpu::kMaxSnapshotRWLists) return false;
    if (req.nPrivateLists) {
        if (!req.privateReadIdx || !req.privateWriteIdx || !req.privateOut)
            return false;
        for (uint32_t i = 0; i < req.nPrivateLists; ++i) {
            if (req.privateReadIdx[i] >= req.nReadLists ||
                req.privateWriteIdx[i] >= req.nWriteLists)
                return false;
        }
    }
    if (req.nSnapshotRW) {
        if (!req.snapshotRWReadIdx || !req.snapshotRWWriteIdx) return false;
        for (uint32_t i = 0; i < req.nSnapshotRW; ++i) {
            if (req.snapshotRWReadIdx[i] >= req.nReadLists ||
                req.snapshotRWWriteIdx[i] >= req.nWriteLists)
                return false;
        }
    }
    if (!std::isfinite(req.posStepY)) return false;
    if (req.nGuardedSlots > gpu::kMaxGuardedSlots) return false;
    if (req.nGuardedSlots) {
        if (!req.guardedSlotIdx || !req.guardedSlotGlobal) return false;
        for (uint32_t i = 0; i < req.nGuardedSlots; ++i) {
            if (req.guardedSlotIdx[i] >= req.nSlots ||
                req.guardedSlotGlobal[i] >= req.nGlobals)
                return false;
        }
    }
    if (req.nWb && !req.wbSlots) return false;
    for (uint32_t i = 0; i < req.nWb; ++i)
        if (!req.wbSlots || req.wbSlots[i] >= req.nSlots) return false;
    if (!req.lanes || !req.maxPerLane) return false;
    const uint32_t stride = gpu::laneOutStride(req.nWb, req.maxListEvents);
    const uint64_t codeBytes = uint64_t(req.codeLen) * 4;
    const uint64_t paramBytes =
        gpu::gpuParamDoubles(req.nWb, req.nReadLists, req.nPrivateLists,
                             req.nSnapshotRW, req.nGuardedSlots) *
        8;
    const uint64_t globBytes =
        uint64_t(std::max<uint32_t>(req.nGlobals, 1)) * 8;
    const uint64_t constBytes =
        uint64_t(std::max<uint32_t>(req.nConstants, 1)) * 8;
    const uint64_t listBytes =
        uint64_t(std::max<uint32_t>(req.nListItems, 1)) * 8;
    // Retain the full-output ABI but reject multi-GiB host allocations before
    // touching GPU state. Existing single-dispatch requests already fit this.
    const uint64_t hostOutBytes = uint64_t(req.lanes) * stride * 8;
    if (hostOutBytes > uint64_t(512) * 1024 * 1024) return false;
    if (req.nGlobals && !req.globals) return false;

    penEnsure();
    if (!penGpu()) return false;
    if (!glComp_ && !initGlCompute()) return false;
    if (!glComp_->ok) return false;
    GlCompute& c = *glComp_;
    GlPen& g = *glPen_;

    uint32_t forceChunk = 0;
    if (const char* text = std::getenv("XYO_GPU_GL_CHUNK_LANES")) {
        char* end = nullptr;
        const unsigned long n = std::strtoul(text, &end, 10);
        if (end == text || *end || !n || n > (1u << 24)) return false;
        forceChunk = uint32_t(n);
    }
    const char* batch = std::getenv("XYO_GPU_GL_BATCH");
    const bool allowChunks = !batch || std::strcmp(batch, "0") != 0;
    const uint64_t scratchBytes = uint64_t(penW_) * uint64_t(penH_) * 4;
    const uint64_t ssboLimit = c.ssboMax > 0 ? uint64_t(c.ssboMax) : 0;
    const uint32_t groupLimit = c.maxGroupsX > 0 ? uint32_t(c.maxGroupsX) : 0;
    auto plan = gpu::planGlChunks(req, ssboLimit, groupLimit,
                                 forceChunk, allowChunks, 0);
    // A fitting single dispatch needs no scratch surface. Only reserve it
    // once a transaction is actually required, preserving old near-limit fits.
    if (plan.ok && plan.lanesPerChunk < req.lanes)
        plan = gpu::planGlChunks(req, ssboLimit, groupLimit,
                                 forceChunk, allowChunks, scratchBytes);
    if (!plan.ok) {
        if (std::getenv("XYO_GPU_DEBUG"))
            std::fprintf(stderr, "gpu exec: capacity/hardware plan rejected lanes=%u chunking=%d\n",
                         req.lanes, int(allowChunks));
        return false;
    }
    const uint32_t chunkMax = plan.lanesPerChunk;
    const bool transactional = chunkMax < req.lanes;
    const uint64_t maxRecs = uint64_t(chunkMax) * req.maxPerLane;
    const uint64_t recBytes = maxRecs * 48;
    const uint64_t idsBytes = maxRecs * 8;
    const uint64_t cntCapBytes = uint64_t(chunkMax) * 4;
    const uint64_t loutCapBytes = uint64_t(chunkMax) * stride * 8;
    if (std::getenv("XYO_GPU_DEBUG") && transactional)
        std::fprintf(stderr, "gpu exec: chunks lanes=%u chunk=%u buffer_bytes=%llu host_bytes=%llu\n",
                     req.lanes, chunkMax, (unsigned long long)plan.chunkBufferBytes,
                     (unsigned long long)plan.hostOutputBytes);

    penFlushGpu();   // 先行ストロークをレーン順で先に描画

    if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) return false;
    while (glGetError() != GL_NO_ERROR) {}   // 既存 GL エラー掃除
    auto restore = [&] {
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    };
    gpuLaneOut_.resize(size_t(req.lanes) * stride);
    // Exact-copy transaction: later guard/overflow/allocation failures must not
    // leave a drawn prefix on the live pen surface before a full CPU fallback.
    auto blitPen = [&](GLuint from, GLuint to) {
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        const GLboolean srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
        const bool complete =
            glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
            glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (complete)
            glBlitFramebuffer(0, 0, penW_, penH_, 0, 0, penW_, penH_,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        const bool ok = complete && glGetError() == GL_NO_ERROR;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
        return ok;
    };
    if (transactional) {
        // Retire previous draws before shrinking/reusing their SSBO storage.
        glFinish();
        if (!c.txnTex) glGenTextures(1, &c.txnTex);
        if (!c.txnFbo) glGenFramebuffers(1, &c.txnFbo);
        if (c.txnW != penW_ || c.txnH != penH_) {
            glBindTexture(GL_TEXTURE_2D, c.txnTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, penW_, penH_, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glBindFramebuffer(GL_FRAMEBUFFER, c.txnFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, c.txnTex, 0);
            const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                                  GL_FRAMEBUFFER_COMPLETE;
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (!complete || glGetError() != GL_NO_ERROR) {
                c.txnW = c.txnH = 0;
                restore(); return false;
            }
            c.txnW = penW_; c.txnH = penH_;
        }
        if (!blitPen(g.fbo, c.txnFbo)) { restore(); return false; }
    }

    // params: fixed20 + wb slots + carried state + lane base + dir/list meta.
    std::vector<double> pr(
        gpu::gpuParamDoubles(req.nWb, req.nReadLists, req.nPrivateLists,
                             req.nSnapshotRW, req.nGuardedSlots),
        0.0);
    pr[0] = req.startX; pr[1] = req.startY;
    pr[2] = req.penSize;
    pr[3] = req.penHSV[0]; pr[4] = req.penHSV[1];
    pr[5] = req.penHSV[2]; pr[6] = req.penHSV[3];
    pr[7] = req.penDown ? 1.0 : 0.0;
    pr[8] = req.fenceL; pr[9] = req.fenceR;
    pr[10] = req.fenceB; pr[11] = req.fenceT;
    pr[12] = double(req.nSlots);
    pr[13] = double(req.nWb);
    pr[14] = double(req.maxPerLane);
    pr[15] = double(req.lanes);         // 範囲外レーンのガード用
    pr[16] = double(req.baseSeed);       // f64 は u32 を正確に表現する
    pr[17] = double(req.codeLen / 2);   // 命令数（ペア）
    pr[18] = double(stride);
    pr[19] = req.miscLimits ? 1.0 : 0.0;
    for (uint32_t i = 0; i < req.nWb; ++i)
        pr[20 + i] = double(req.wbSlots[i]);
    // lanes>0 の初期状態（全終了経路が一様と証明されたもののみ）
    {
        uint32_t eb = 20 + req.nWb;
        pr[eb] = req.penDownAll ? 1.0 : 0.0;
        pr[eb + 1] = double(req.endAttrMask);
        for (int k = 0; k < 5; ++k) pr[eb + 2 + k] = req.endAttr[k];
    }
    pr[28 + req.nWb] = req.startDirection;
    pr[29 + req.nWb] =
        gpu::gpuListMeta(req.maxListEvents, req.nPrivateLists,
                         req.nSnapshotRW, req.nGuardedSlots);
    pr[30 + req.nWb] = double(req.nReadLists);
    for (uint32_t i = 0; i <= req.nReadLists; ++i)
        pr[31 + req.nWb + i] =
            req.listOffsets ? double(req.listOffsets[i]) : 0.0;
    if (req.nPrivateLists || req.nSnapshotRW || req.nGuardedSlots) {
        const uint32_t pb = 32 + req.nWb + req.nReadLists;
        pr[pb] = double(req.lanes - 1);
        for (uint32_t p = 0; p < req.nPrivateLists; ++p) {
            pr[pb + 1 + 2 * p] = double(req.privateReadIdx[p]);
            pr[pb + 2 + 2 * p] = double(req.privateWriteIdx[p]);
        }
        const uint32_t sb = pb + 1 + 2 * req.nPrivateLists;
        for (uint32_t p = 0; p < req.nSnapshotRW; ++p) {
            pr[sb + 2 * p] = double(req.snapshotRWReadIdx[p]);
            pr[sb + 2 * p + 1] = double(req.snapshotRWWriteIdx[p]);
        }
        const uint32_t gb = sb + 2 * req.nSnapshotRW;
        for (uint32_t p = 0; p < req.nGuardedSlots; ++p) {
            pr[gb + 2 * p] = double(req.guardedSlotIdx[p]);
            pr[gb + 2 * p + 1] = double(req.guardedSlotGlobal[p]);
        }
    }

    pr[pr.size() - 1] = req.posStepY;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.paramsB);
    glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(paramBytes),
                 pr.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.globalsB);
    glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(globBytes),
                 req.globals, GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.codeB);
    glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(codeBytes),
                 req.code, GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.constsB);
    glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(constBytes),
                 req.nConstants ? static_cast<const void*>(req.constants)
                                : nullptr,
                 GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.listsB);
    if (req.nListItems && c.listsCacheValid &&
        c.listsCache.size() == size_t(req.nListItems)) {
        const double* src = req.listItems;
        double* cache = c.listsCache.data();
        const size_t n = size_t(req.nListItems);
        size_t i = 0, runs = 0;
        bool full = false;
        while (i < n) {
            while (i < n && src[i] == cache[i]) ++i;
            if (i >= n) break;
            size_t j = i + 1;
            while (j < n && src[j] != cache[j]) ++j;
            if (++runs > 64) { full = true; break; }
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, GLintptr(i * 8),
                            GLsizeiptr((j - i) * 8), src + i);
            std::memcpy(cache + i, src + i, (j - i) * 8);
            i = j;
        }
        if (full) {
            glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(listBytes),
                         src, GL_STREAM_DRAW);
            std::memcpy(cache, src, n * 8);
        }
    } else {
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(listBytes),
                     req.nListItems
                         ? static_cast<const void*>(req.listItems)
                         : nullptr,
                     GL_STREAM_DRAW);
        if (req.nListItems)
            c.listsCache.assign(req.listItems,
                                req.listItems + req.nListItems);
        else
            c.listsCache.clear();
        c.listsCacheValid = true;
    }

    // Allocate one chunk, not the whole request. Shrink retained VM buffers
    // when chunking so an earlier large request cannot evade the chunk budget.
    auto ensure = [&](GLuint buf, uint64_t need, size_t& cap) {
        if (cap < need || (transactional && cap != need)) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
            glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(need),
                         nullptr, GL_STREAM_DRAW);
            cap = size_t(need);
        }
    };
    ensure(c.recsB, recBytes, c.recCap);
    ensure(c.cntsB, cntCapBytes, c.cntCap);
    ensure(c.loutB, loutCapBytes, c.loutCap);
    ensure(c.idsB, idsBytes, c.idsCap);
    ensure(c.offsB, cntCapBytes, c.offsCap);
    c.cntReadback.resize(chunkMax);
    c.ordOffsets.resize(chunkMax);
    if (glGetError() != GL_NO_ERROR) {
        // 確保失敗を容量キャッシュが隠さないよう全リセット
        c.recCap = c.cntCap = c.loutCap = c.idsCap = c.offsCap = 0;
        restore();
        return false;
    }

    if (req.nPrivateLists) {
        const uint64_t privBytes =
            uint64_t(chunkMax) * req.nPrivateLists *
            (gpu::kPrivateListCap + 1) * 8;
        const uint64_t poutBytes =
            uint64_t(req.nPrivateLists) *
            (gpu::kPrivateListCap + 1) * 8;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.privB);
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(privBytes), nullptr,
                     GL_STREAM_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.poutB);
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(poutBytes), nullptr,
                     GL_STREAM_DRAW);
        if (glGetError() != GL_NO_ERROR) {
            if (std::getenv("XYO_GPU_DEBUG"))
                std::fprintf(stderr, "gpu exec: private buffer alloc failed\n");
            restore();
            return false;
        }
    }
    uint64_t allRecords = 0;
    for (uint32_t base = 0; base < req.lanes;) {
        const uint32_t count = std::min(chunkMax, req.lanes - base);
        const uint32_t groups = (count + 63) / 64;
        const uint64_t cntBytes = uint64_t(count) * 4;
        const uint64_t loutBytes = uint64_t(count) * stride * 8;
        const uint64_t offsBytes = cntBytes;
        pr[15] = double(count);
        pr[27 + req.nWb] = double(base);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.paramsB);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(paramBytes), pr.data());
        glUseProgram(c.cs);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, c.paramsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, c.codeB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, c.recsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, c.cntsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, c.loutB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, c.globalsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, c.constsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, c.listsB);
        if (req.nPrivateLists) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, c.privB);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, c.poutB);
        } else {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, c.listsB);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, c.listsB);
        }
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT |
                        GL_BUFFER_UPDATE_BARRIER_BIT);

        ++gpuLastChunks_;
        // Validate this chunk before drawing it to the private transaction.
        // cnts[lane] = recN | (guarded ? 0x80000000)
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.cntsB);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                           GLsizeiptr(cntBytes), c.cntReadback.data());
        // 排他的レーンオフセット（排順 id = (lane<<32)|stroke の natural
        // 順序 — 一般ソート不要）。guarded/超過レーンはここで拒否。
        uint64_t totalRecords = 0;
        bool countsOk = gpu::penOrderOffsets(c.cntReadback.data(), count,
                                             req.maxPerLane,
                                             c.ordOffsets.data(),
                                             &totalRecords);
        req.overflow = !countsOk;
        if (!countsOk && std::getenv("XYO_DEBUG"))
            std::fprintf(stderr, "gpu exec: stroke overflow/guard\n");
        if (!countsOk && std::getenv("XYO_GPU_DEBUG")) {
            for (uint32_t li = 0; li < count; ++li) {
                uint32_t word = c.cntReadback[li];
                if (word & 0x80000000u) {
                    std::fprintf(stderr,
                                 "gpu guard: lane=%u code=%u slot=%u recN=%u\n",
                                 li, (word >> 24) & 0x7Fu,
                                 (word >> 16) & 0xFFu, word & 0xFFFFu);
                    break;
                }
            }
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.loutB);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                           GLsizeiptr(loutBytes),
                           gpuLaneOut_.data() + size_t(base) * stride);
        if (req.nPrivateLists && base + count == req.lanes) {
            const uint64_t poutBytes =
                uint64_t(req.nPrivateLists) *
                (gpu::kPrivateListCap + 1) * 8;
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.poutB);
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                               GLsizeiptr(poutBytes), req.privateOut);
        }
        const GLenum gerr = glGetError();
        if (!countsOk || gerr != GL_NO_ERROR) {
            if (std::getenv("XYO_GPU_DEBUG"))
                std::fprintf(stderr,
                             "gpu exec: fail countsOk=%d glerr=0x%x\n",
                             int(countsOk), unsigned(gerr));
            restore();
            return false;
        }

        // draw-id stream の実体化: 1 レーン = 1 呼出しで
        // ids[offs[lane]+stroke] = uvec2(stroke, lane)。readback なし。
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.offsB);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(offsBytes),
                        c.ordOffsets.data());
        glUseProgram(c.ordCs);
        glUniform1ui(c.ordULanes, count);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, c.cntsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, c.idsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, c.offsB);
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        if (glGetError() != GL_NO_ERROR) { restore(); return false; }

        // レコード描画: VS が compact な draw-id stream 経由で
        // 逐次順にレコードを読みクアッド展開（実レコード数のみ — パッド分
        // は描画しない）。分割時は最後まで private FBO にのみ書く。
        glBindFramebuffer(GL_FRAMEBUFFER, transactional ? c.txnFbo : g.fbo);
        glViewport(0, 0, penW_, penH_);
        glUseProgram(c.rp);
        glUniform2f(c.uSize, float(penW_), float(penH_));
        glUniform2f(c.uHalf, float(stageW_ / 2), float(stageH_ / 2));
        glUniform1f(c.uScale, float(penScale_));
        glUniform1ui(c.uMax, req.maxPerLane);
        glUniform1i(c.uOrd, 1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, c.recsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, c.cntsB);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, c.idsB);
        if (c.vao) glBindVertexArray(c.vao);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        if (glGetError() != GL_NO_ERROR) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            restore();
            return false;
        }
        if (totalRecords > 0)
            glDrawArrays(GL_TRIANGLES, 0, GLsizei(totalRecords * 6));
        if (glGetError() != GL_NO_ERROR) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            restore();
            return false;
        }
        // Next chunk overwrites SSBOs read by this draw. Order those writes after
        // all earlier shader reads, not only after earlier compute writes.
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        allRecords += totalRecords;
        base += count;
    }
    // One publication only after every chunk has passed all guards and draws.
    // GL context/device loss is not a recoverable CPU-fallback transaction.
    if (transactional && !blitPen(c.txnFbo, g.fbo)) {
        restore(); return false;
    }
    g.fboDirty = true;
    g.sdlTexDirty = true;
    req.nRecords = uint32_t(std::min<uint64_t>(allRecords, UINT32_MAX));
    req.laneOut = gpuLaneOut_.data();
    restore();
    req.executed = true;
    return true;
}

namespace {

const char* kNativeDetSrc = R"GLSL(#version 430 core
layout(local_size_x=64) in;
layout(std430, binding=4) buffer O { uint ob[]; };
uniform uint uTotal;
uniform uint uColOff;
uniform uint uLast;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= uTotal) return;
    uint cur = ob[uColOff + i];
    uint prev = (i == 0u) ? uLast : ob[uColOff + i - 1u];
    if (cur != prev) atomicMin(ob[1], i);
}
)GLSL";

const char* kNativeRowSrc = R"GLSL(#version 430 core
layout(local_size_x=64) in;
layout(std430, binding=2) writeonly buffer R { vec4 recs[]; };
layout(std430, binding=3) writeonly buffer N { uint cnts[]; };
layout(std430, binding=4) buffer O { uint ob[]; };
uniform uint uCols;
uniform uint uRows;
uniform uint uCap;
uniform uint uColOff;
uniform float uStepX;
uniform float uStepY;
uniform vec4 uBrush;
uniform vec4 uFence;
uniform uint uLast;

vec4 coldec_(uint bits) {
    float f = uintBitsToFloat(bits);
    uint ci = !isnan(f) && !isinf(f) && f >= 0.0 && f < 4294967296.0
                  ? uint(f) : 0u;
    uint a = (ci >> 24u) & 0xFFu;
    vec3 c = vec3(float((ci >> 16u) & 0xFFu),
                  float((ci >> 8u) & 0xFFu), float(ci & 0xFFu)) / 255.0;
    float al = (a > 0u && a < 255u) ? float(a) / 255.0 : 1.0;
    return vec4(c, al);
}
uint colbits_(uint i) { return ob[uColOff + i]; }
float fx_(float x) { return clamp(x, uFence.x, uFence.y); }
float fy_(float y) { return clamp(y, uFence.z, uFence.w); }

void stroke_(uint row, uint n, float x0, float y0, float x1, float y1,
             vec4 rgba, float size) {
    if (n >= uCap) { atomicOr(ob[0], 16u); return; }
    uint i = (row * uCap + n) * 3u;
    recs[i] = vec4(x0, y0, x1, y1);
    recs[i + 1u] = vec4(size, rgba.r, rgba.g, rgba.b);
    recs[i + 2u] = vec4(rgba.a, 0.0, 0.0, 0.0);
}

void main() {
    uint row = gl_GlobalInvocationID.x;
    if (row >= uRows) return;
    float x0 = uintBitsToFloat(ob[uColOff - 2u]);
    float y0 = uintBitsToFloat(ob[uColOff - 1u]);
    float size = uintBitsToFloat(ob[uColOff - 10u]);
    uint base = row * uCols;
    uint firstCh = ob[1];
    vec4 brush =
        (row == 0u || base < firstCh) ? uBrush : coldec_(colbits_(base - 1u));
    float y = fy_(y0 + float(row) * uStepY);
    uint n = 0u;
    float sx = fx_(x0);
    stroke_(row, n, sx, y, sx, y, brush, size);
    ++n;
    uint prev = (base == 0u) ? uLast : colbits_(base - 1u);
    float px = x0;
    for (uint j = 0u; j < uCols; ++j) {
        uint c = colbits_(base + j);
        if (c != prev) {
            float x = x0 + float(j) * uStepX;
            stroke_(row, n, fx_(px), y, fx_(x), y, brush, size);
            ++n;
            brush = coldec_(c);
            px = x;
            prev = c;
        }
    }
    stroke_(row, n, fx_(px), y, fx_(x0 + float(uCols) * uStepX), y, brush,
            size);
    ++n;
    cnts[row] = n;
}
)GLSL";

std::string nativeVariant(const std::string& src, int capture) {
    size_t nl = src.find('\n');
    if (nl == std::string::npos) return src;
    std::string out = src.substr(0, nl + 1);
    out += "#define XYO_NATIVE_CAPTURE ";
    out += capture ? '1' : '0';
    out += '\n';
    out += src.substr(nl + 1);
    return out;
}

} // namespace

bool SdlRenderer::penUploadGpu() {
    // interop 有効時: ペン FBO は SDL テクスチャそのものなので、
    // 未描画バッチを流すだけで表示経路の readback / 変換 / upload が不要。
    if (!penGpu()) return false;
    GlPen& g = *glPen_;
    if (!g.interop) return false;
    penFlushGpu();
    return true;
}

bool SdlRenderer::gpuExecNative(gpu::NativeRequest& req) {
    if (std::getenv("XYO_PEN_CPU")) return false;
    if (const char* g0 = std::getenv("XYO_GPU"))
        if (g0[0] == '0' && g0[1] == '\0') return false;
    if (!req.program || !req.vars || !req.cols || !req.rows) return false;
    const gpu::NativeProgram& np = *req.program;
    penEnsure();
    if (!penGpu()) return false;
    if (!glComp_ && !initGlCompute()) return false;
    if (!glComp_->ok) return false;
    GlCompute& c = *glComp_;
    GlPen& g = *glPen_;

    penFlushGpu();

    if (SDL_GL_MakeCurrent(window_, g.ctx) != 0) return false;
    while (glGetError() != GL_NO_ERROR) {}
    auto restore = [&]() {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    };

    const bool timing =
        c.timCount < 8 && std::getenv("XYO_GPU_TIMING");
    auto tnow = []() { return std::chrono::steady_clock::now(); };
    auto tms = [](std::chrono::steady_clock::time_point a,
                  std::chrono::steady_clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    const auto tTotal = tnow();
    if (timing && !c.timQ[0]) glGenQueries(4, c.timQ);
    const bool useQ = timing && c.timQ[0] != 0;
    double cpuPrograms = 0, cpuUpload = 0, cpuFastStatus = 0,
           cpuRowStatus = 0, cpuOutputs = 0;
    auto tPh = tnow();

    const uint64_t total64 = uint64_t(req.cols) * req.rows;
    if (total64 == 0 || total64 > 0xFFFFFFFFull ||
        !std::isfinite(req.res) || req.res <= 0.0f) {
        restore();
        return false;
    }
    const uint32_t total = uint32_t(total64);
    const uint32_t nWb = uint32_t(np.writtenVars.size());
    const bool path = np.path;
    if (path && req.penDown) {
        restore();
        return false;
    }
    const uint32_t recPerLane =
        path ? gpu::kNativePathMaxPerLane : req.cols + 2;
    const uint32_t drawLanes = path ? total : req.rows;
    const uint32_t colOff = 2 + nWb + 10;
    const uint64_t obInts64 = uint64_t(colOff) + total;
    if (obInts64 > 0xFFFFFFFFull) {
        restore();
        return false;
    }
    const uint32_t obInts = uint32_t(obInts64);
    const bool hasAccum =
        !np.accumVars[0].id.empty() || !np.accumVars[1].id.empty() ||
        !np.accumVars[2].id.empty();

    GLint64 maxSsbo = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &maxSsbo);
    GLint maxGroups = 0;
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &maxGroups);
    if (np.sharedStack) {
        GLint smem = 0;
        glGetIntegerv(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, &smem);
        if (smem < 32768) {
            restore();
            return false;
        }
    }
    auto fits = [&](uint64_t bytes) {
        return maxSsbo > 0 && bytes <= uint64_t(maxSsbo);
    };
    const uint64_t recBytes = uint64_t(drawLanes) * recPerLane * 3 * 16;
    const uint64_t obBytes = uint64_t(obInts) * 4;
    const uint64_t accumBytes = uint64_t(total) * 16;
    const uint64_t paramBytes = uint64_t(gpu::kNativeParamBase + req.nVars) * 4;
    const uint64_t metaBytes =
        std::max<uint64_t>(4, uint64_t(req.listNoneWords) * 4);
    const uint64_t leBytes = uint64_t(req.listElems) * 4;
    const uint64_t totalAlloc = recBytes + obBytes + paramBytes + metaBytes +
                                leBytes + uint64_t(std::max(drawLanes, total)) * 4 +
                                (hasAccum ? accumBytes * 2 : 0);
    if (!fits(recBytes) || !fits(obBytes) ||
        !fits(paramBytes) || !fits(metaBytes) || !fits(leBytes) ||
        (hasAccum && !fits(accumBytes)) ||
        totalAlloc > uint64_t(512) * 1024 * 1024 ||
        uint64_t(drawLanes) * recPerLane * 6 >
            uint64_t(std::numeric_limits<GLsizei>::max()) ||
        (total + 63) / 64 > uint32_t(maxGroups)) {
        restore();
        return false;
    }

    auto getProgs = [&]() -> GlCompute::NativeProgs* {
        auto it = c.nprogs.find(np.source);
        if (it != c.nprogs.end()) return &it->second;
        if (c.nprogOrder.size() >= 32) {
            auto& old = c.nprogs[c.nprogOrder.front()];
            if (old.fast) glDeleteProgram(old.fast);
            if (old.capture) glDeleteProgram(old.capture);
            c.nprogs.erase(c.nprogOrder.front());
            c.nprogOrder.pop_front();
        }
        GlCompute::NativeProgs p{};
        std::string s0 = nativeVariant(np.source, 0);
        std::string s1 = nativeVariant(np.source, 1);
        GLuint cs0 = gpuCompile(GL_COMPUTE_SHADER, s0.c_str());
        GLuint cs1 = gpuCompile(GL_COMPUTE_SHADER, s1.c_str());
        if (cs0) {
            p.fast = gpuLink(cs0);
            glDeleteShader(cs0);
        }
        if (cs1) {
            p.capture = gpuLink(cs1);
            glDeleteShader(cs1);
        }
        if (!p.fast || !p.capture) {
            if (p.fast) glDeleteProgram(p.fast);
            if (p.capture) glDeleteProgram(p.capture);
            return nullptr;
        }
        p.uBaseFast = glGetUniformLocation(p.fast, "uBasePixel");
        p.uDispFast = glGetUniformLocation(p.fast, "uDispatchPixels");
        p.uColsFast = glGetUniformLocation(p.fast, "uCols");
        p.uTotalFast = glGetUniformLocation(p.fast, "uTotal");
        p.uSeedFast = glGetUniformLocation(p.fast, "uSeed");
        p.uBaseCap = glGetUniformLocation(p.capture, "uBasePixel");
        p.uDispCap = glGetUniformLocation(p.capture, "uDispatchPixels");
        p.uColsCap = glGetUniformLocation(p.capture, "uCols");
        p.uTotalCap = glGetUniformLocation(p.capture, "uTotal");
        p.uSeedCap = glGetUniformLocation(p.capture, "uSeed");
        p.uMetaFast = glGetUniformLocation(p.fast, "lmeta");
        p.uMetaCap = glGetUniformLocation(p.capture, "lmeta");
        auto r = c.nprogs.emplace(np.source, p);
        c.nprogOrder.push_back(np.source);
        return &r.first->second;
    };
    if (timing) tPh = tnow();
    GlCompute::NativeProgs* progs = getProgs();
    if (!progs) { restore(); return false; }

    if (!path) {
        if (!c.detCs) {
            GLuint s = gpuCompile(GL_COMPUTE_SHADER, kNativeDetSrc);
            if (s) { c.detCs = gpuLink(s); glDeleteShader(s); }
            if (!c.detCs) { restore(); return false; }
            c.detUTotal = glGetUniformLocation(c.detCs, "uTotal");
            c.detUColOff = glGetUniformLocation(c.detCs, "uColOff");
            c.detULast = glGetUniformLocation(c.detCs, "uLast");
        }
        if (!c.rowCs) {
            GLuint s = gpuCompile(GL_COMPUTE_SHADER, kNativeRowSrc);
            if (s) { c.rowCs = gpuLink(s); glDeleteShader(s); }
            if (!c.rowCs) { restore(); return false; }
            c.rowUCols = glGetUniformLocation(c.rowCs, "uCols");
            c.rowURows = glGetUniformLocation(c.rowCs, "uRows");
            c.rowUCap = glGetUniformLocation(c.rowCs, "uCap");
            c.rowUColOff = glGetUniformLocation(c.rowCs, "uColOff");
            c.rowUStepX = glGetUniformLocation(c.rowCs, "uStepX");
            c.rowUStepY = glGetUniformLocation(c.rowCs, "uStepY");
            c.rowUBrush = glGetUniformLocation(c.rowCs, "uBrush");
            c.rowUFence = glGetUniformLocation(c.rowCs, "uFence");
            c.rowULast = glGetUniformLocation(c.rowCs, "uLast");
        }
    }
    if (timing) { cpuPrograms = tms(tPh, tnow()); tPh = tnow(); }

    if (!c.nParamsB) {
        glGenBuffers(1, &c.nParamsB);
        glGenBuffers(1, &c.nMetaB);
        glGenBuffers(1, &c.nObB);
        glGenBuffers(1, &c.nLeB);
        glGenBuffers(1, &c.nAiB);
        glGenBuffers(1, &c.nAoB);
    }
    auto ensure = [&](GLuint buf, uint64_t need, size_t& cap) {
        if (cap < need) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
            glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(need),
                         nullptr, GL_STREAM_DRAW);
            cap = size_t(need);
        }
    };
    ensure(c.nParamsB, paramBytes, c.nParamCap);
    ensure(c.nMetaB, std::max<uint64_t>(metaBytes, 8), c.nMetaCap);
    ensure(c.nObB, obBytes, c.nObCap);
    ensure(c.nLeB, std::max<uint64_t>(leBytes, 8), c.nLeCap);
    ensure(c.recsB, recBytes, c.recCap);
    ensure(c.cntsB, uint64_t(std::max(drawLanes, total)) * 4, c.cntCap);
    if (hasAccum) {
        ensure(c.nAiB, accumBytes, c.nAiCap);
        ensure(c.nAoB, accumBytes, c.nAoCap);
    }

    if (c.nSceneProg != req.program || c.nScene != req.sceneVersion) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nMetaB);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                        GLsizeiptr(metaBytes),
                        req.listNoneWords ? static_cast<const void*>(req.listNone)
                                          : nullptr);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nLeB);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                        GLsizeiptr(leBytes),
                        req.listElems ? static_cast<const void*>(req.listData)
                                      : nullptr);
        c.nScene = req.sceneVersion;
        c.nSceneProg = req.program;
    }

    std::vector<float> pr(gpu::kNativeParamBase + req.nVars);
    pr[0] = float(req.cols);
    pr[1] = float(req.rows);
    pr[2] = req.res;
    pr[3] = float(total);
    std::memcpy(&pr[4], &req.baseSeed, 4);
    pr[5] = req.fenceL; pr[6] = req.fenceR;
    pr[7] = req.fenceB; pr[8] = req.fenceT;
    pr[9] = req.startX; pr[10] = req.startY;
    pr[11] = req.penSize;
    pr[12] = req.penRGBA[0]; pr[13] = req.penRGBA[1];
    pr[14] = req.penRGBA[2]; pr[15] = req.penRGBA[3];
    pr[16] = req.penDown ? 1.0f : 0.0f;
    pr[17] = req.lastColor;
    pr[18] = req.miscLimits ? 1.0f : 0.0f;
    pr[19] = req.accumReset ? 1.0f : 0.0f;
    pr[20] = float(req.accumLens[0]); pr[21] = float(req.accumLens[1]);
    pr[22] = float(req.accumLens[2]); pr[23] = float(req.accumLens[3]);
    pr[24] = float(recPerLane);
    pr[25] = float(req.nVars);
    std::memcpy(&pr[gpu::kNativeParamBase], req.vars, req.nVars * 4);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nParamsB);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(paramBytes),
                    pr.data());

    if (hasAccum) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nAiB);
        if (req.accumIn) {
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                            GLsizeiptr(accumBytes), req.accumIn);
            c.nAccumValid = true;
        } else if (!c.nAccumValid || req.accumReset) {
            glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_RGBA32F,
                              GL_RGBA, GL_FLOAT, nullptr);
            c.nAccumValid = true;
        }
    }

    {
        uint32_t init[2] = {0u, 0xFFFFFFFFu};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nObB);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 8, init);
    }

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, c.nParamsB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, c.nMetaB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, c.recsB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, c.cntsB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, c.nObB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, c.nLeB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, c.nAiB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, c.nAoB);
    if (timing) cpuUpload = tms(tPh, tnow());

    glUseProgram(progs->fast);
    if (np.lists.size() && req.listMeta && progs->uMetaFast >= 0)
        glUniform2uiv(progs->uMetaFast, GLsizei(np.lists.size()),
                      reinterpret_cast<const GLuint*>(req.listMeta));
    glUniform1ui(progs->uBaseFast, 0u);
    glUniform1ui(progs->uDispFast, total);
    glUniform1ui(progs->uColsFast, req.cols);
    glUniform1ui(progs->uTotalFast, total);
    glUniform1ui(progs->uSeedFast, req.baseSeed);
    if (useQ) glBeginQuery(GL_TIME_ELAPSED, c.timQ[0]);
    glDispatchCompute((total + 63) / 64, 1, 1);
    if (useQ) glEndQuery(GL_TIME_ELAPSED);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT |
                    GL_BUFFER_UPDATE_BARRIER_BIT);

    glUseProgram(progs->capture);
    if (np.lists.size() && req.listMeta && progs->uMetaCap >= 0)
        glUniform2uiv(progs->uMetaCap, GLsizei(np.lists.size()),
                      reinterpret_cast<const GLuint*>(req.listMeta));
    glUniform1ui(progs->uBaseCap, total - 1);
    glUniform1ui(progs->uDispCap, 1u);
    glUniform1ui(progs->uColsCap, req.cols);
    glUniform1ui(progs->uTotalCap, total);
    glUniform1ui(progs->uSeedCap, req.baseSeed);
    if (useQ) glBeginQuery(GL_TIME_ELAPSED, c.timQ[1]);
    glDispatchCompute(1, 1, 1);
    if (useQ) glEndQuery(GL_TIME_ELAPSED);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT |
                    GL_BUFFER_UPDATE_BARRIER_BIT);

    if (timing) tPh = tnow();
    uint32_t status[8];
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nObB);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(status), status);
    if (timing) cpuFastStatus = tms(tPh, tnow());
    req.overflow = status[0] != 0u;
    if (req.overflow) {
        if (std::getenv("XYO_DEBUG"))
            std::fprintf(stderr, "gpu native: err=%08x\n", status[0]);
        restore();
        return false;
    }

    if (!path) {
        uint32_t lastBits;
        std::memcpy(&lastBits, &req.lastColor, 4);
        glUseProgram(c.detCs);
        glUniform1ui(c.detUTotal, total);
        glUniform1ui(c.detUColOff, colOff);
        glUniform1ui(c.detULast, lastBits);
        if (useQ) glBeginQuery(GL_TIME_ELAPSED, c.timQ[2]);
        glDispatchCompute((total + 63) / 64, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT |
                        GL_BUFFER_UPDATE_BARRIER_BIT);

        float sx = np.slotStepX >= 0 ? req.vars[np.slotStepX] : req.res;
        float sy = np.slotStepY >= 0 ? req.vars[np.slotStepY] : req.res;
        glUseProgram(c.rowCs);
        glUniform1ui(c.rowUCols, req.cols);
        glUniform1ui(c.rowURows, req.rows);
        glUniform1ui(c.rowUCap, recPerLane);
        glUniform1ui(c.rowUColOff, colOff);
        glUniform1f(c.rowUStepX, sx);
        glUniform1f(c.rowUStepY, sy);
        glUniform4f(c.rowUBrush, req.penRGBA[0], req.penRGBA[1],
                    req.penRGBA[2], req.penRGBA[3]);
        glUniform4f(c.rowUFence, req.fenceL, req.fenceR, req.fenceB,
                    req.fenceT);
        glUniform1ui(c.rowULast, lastBits);
        glDispatchCompute((req.rows + 63) / 64, 1, 1);
        if (useQ) glEndQuery(GL_TIME_ELAPSED);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT |
                        GL_BUFFER_UPDATE_BARRIER_BIT |
                        GL_VERTEX_SHADER_BIT);

        if (timing) tPh = tnow();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nObB);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(status),
                           status);
        if (timing) cpuRowStatus = tms(tPh, tnow());
        if (status[0] != 0u) {
            req.overflow = true;
            if (std::getenv("XYO_DEBUG"))
                std::fprintf(stderr, "gpu native: row err=%08x\n",
                             status[0]);
            restore();
            return false;
        }
    }

    if (timing) tPh = tnow();
    c.nScalar.resize(nWb + 11);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nObB);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 8,
                       GLsizeiptr((nWb + 10) * 4), c.nScalar.data());
    {
        uint32_t lc = 0;
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER,
                           GLsizeiptr(colOff + total - 1) * 4, 4, &lc);
        float lf;
        std::memcpy(&lf, &lc, 4);
        c.nScalar[nWb + 10] = lf;
    }
    req.scalarOut = c.nScalar.data();
    req.nScalarOut = nWb + 11;

    if (hasAccum) {
        c.nAccum.resize(size_t(total) * 4);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, c.nAoB);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                           GLsizeiptr(accumBytes), c.nAccum.data());
        req.accumOut = c.nAccum.data();
        std::swap(c.nAiB, c.nAoB);
        std::swap(c.nAiCap, c.nAoCap);
        c.nAccumValid = true;
    }
    if (timing) cpuOutputs = tms(tPh, tnow());

    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, penW_, penH_);
    if (!path) {
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glUseProgram(c.rp);
    glUniform2f(c.uSize, float(penW_), float(penH_));
    glUniform2f(c.uHalf, float(stageW_ / 2), float(stageH_ / 2));
    glUniform1f(c.uScale, float(penScale_));
    glUniform1ui(c.uMax, recPerLane);
    glUniform1i(c.uOrd, 0);   // native は lane-major パッド描画のまま
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, c.recsB);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, c.cntsB);
    if (c.vao) glBindVertexArray(c.vao);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    if (useQ) glBeginQuery(GL_TIME_ELAPSED, c.timQ[3]);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(drawLanes * recPerLane * 6));
    if (useQ) glEndQuery(GL_TIME_ELAPSED);
    if (glGetError() != GL_NO_ERROR) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        restore();
        return false;
    }
    g.fboDirty = true;
    g.sdlTexDirty = true;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    if (glGetError() != GL_NO_ERROR) {
        restore();
        return false;
    }

    GLuint64 qns[4] = {0, 0, 0, 0};
    if (useQ) {
        glGetQueryObjectui64v(c.timQ[0], GL_QUERY_RESULT, &qns[0]);
        glGetQueryObjectui64v(c.timQ[1], GL_QUERY_RESULT, &qns[1]);
        if (!path)
            glGetQueryObjectui64v(c.timQ[2], GL_QUERY_RESULT, &qns[2]);
        glGetQueryObjectui64v(c.timQ[3], GL_QUERY_RESULT, &qns[3]);
    }

    restore();
    req.executed = true;
    if (timing) {
        ++c.timCount;
        std::fprintf(stderr,
            "xyo-native-timing gpu_fast_ns=%llu gpu_capture_ns=%llu "
            "gpu_row_ns=%llu gpu_draw_ns=%llu cpu_programs_ms=%.3f "
            "cpu_upload_ms=%.3f cpu_fast_status_ms=%.3f "
            "cpu_row_status_ms=%.3f cpu_outputs_ms=%.3f "
            "cpu_total_ms=%.3f cols=%u rows=%u mode=%s\n",
            (unsigned long long)qns[0], (unsigned long long)qns[1],
            (unsigned long long)qns[2], (unsigned long long)qns[3],
            cpuPrograms, cpuUpload, cpuFastStatus, cpuRowStatus,
            cpuOutputs, tms(tTotal, tnow()), req.cols, req.rows,
            path ? "path" : "ray");
    }
    if (std::getenv("XYO_DEBUG"))
        std::fprintf(stderr, "gpu native: executed %ux%u\n", req.cols,
                     req.rows);
    return true;
}

#else
// macOS uses FBO strokes but cannot use the GL 4.3 compute/interop upload path.
// drawPenLayer() will call penSyncCpu() before uploading to SDL.
bool SdlRenderer::penUploadGpu() { return false; }
bool SdlRenderer::gpuComputeAllowed() {
    if (gpuSwState_ == 2) return false;
    if (gpuSwState_ == 1) return true;
    if (!glPen_ || !glPen_->ctx) return true;   // 初回 init 時に判定
    if (SDL_GL_MakeCurrent(window_, glPen_->ctx) != 0) return true;
    if (const char* gr = reinterpret_cast<const char*>(
            glGetString(GL_RENDERER))) {
        std::string rn = gr;
        for (char& ch : rn)
            ch = char(std::tolower(static_cast<unsigned char>(ch)));
        const bool software =
            rn.find("llvmpipe") != std::string::npos ||
            rn.find("softpipe") != std::string::npos ||
            rn.find("swrast") != std::string::npos ||
            rn.find("swiftshader") != std::string::npos ||
            rn.find("software") != std::string::npos ||
            rn.find("basic render") != std::string::npos;
        auto envOn = [](const char* name) {
            const char* e = std::getenv(name);
            return e && e[0] && e[0] != '0';
        };
        const bool force = envOn("XYO_GPU_SOFTWARE") ||
                           envOn("XYO_GPU_FORCE") || envOn("XYO_TEST_GPU");
        if (software && !force) {
            gpuSwState_ = 2;
            if (std::getenv("XYO_GPU_DEBUG"))
                std::fprintf(stderr,
                             "gpu exec: software OpenGL (%s); CPU fallback "
                             "(set XYO_GPU_SOFTWARE=1 to force)\n",
                             gr);
        } else {
            gpuSwState_ = 1;
        }
    } else {
        gpuSwState_ = 1;
    }
    if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    return gpuSwState_ != 2;
}

bool SdlRenderer::initGlCompute() { return false; }
bool SdlRenderer::gpuExecParallel(gpu::ExecRequest&) { return false; }
bool SdlRenderer::gpuExecNative(gpu::NativeRequest&) { return false; }
#endif

void SdlRenderer::getFenceRect(int drawableID, double out[4]) const {
    out[0] = -stageW_ / 2.0; out[1] = stageW_ / 2.0;
    out[2] = -stageH_ / 2.0; out[3] = stageH_ / 2.0;
    const Drawable* d = drawableFor(drawableID);
    if (!d || !d->target) return;
    Target* t = d->target;
    double bounds[4] = {t->x, t->x, t->y, t->y};
    if (skinForTarget(t)) getDrawableBounds(drawableID, bounds);
    double inset = std::floor(
        std::min(bounds[1] - bounds[0], bounds[2] - bounds[3]) / 2);
    double sx = stageW_ / 2.0 - std::min(15.0, inset);
    double sy = stageH_ / 2.0 - std::min(15.0, inset);
    // getFencedPosition と同じ式の矩形化:
    // x ∈ [-sx-(boundsR-tx), sx-(boundsL-tx)]  y ∈ [-sy-(boundsT-ty), sy-(boundsB-ty)]
    out[0] = -sx - (bounds[1] - t->x);
    out[1] = sx - (bounds[0] - t->x);
    out[2] = -sy - (bounds[2] - t->y);
    out[3] = sy - (bounds[3] - t->y);
}

#else

bool SdlRenderer::penGpu() const { return false; }
bool SdlRenderer::initGlPen() { return false; }
void SdlRenderer::penFlushGpu() {}
void SdlRenderer::penSyncCpu(bool) {}
void SdlRenderer::penStrokeGpu(const float[4], float, float, float,
                               float, float, float) {}
bool SdlRenderer::gpuComputeAllowed() {
    if (gpuSwState_ == 2) return false;
    if (gpuSwState_ == 1) return true;
    if (!glPen_ || !glPen_->ctx) return true;   // 初回 init 時に判定
    if (SDL_GL_MakeCurrent(window_, glPen_->ctx) != 0) return true;
    if (const char* gr = reinterpret_cast<const char*>(
            glGetString(GL_RENDERER))) {
        std::string rn = gr;
        for (char& ch : rn)
            ch = char(std::tolower(static_cast<unsigned char>(ch)));
        const bool software =
            rn.find("llvmpipe") != std::string::npos ||
            rn.find("softpipe") != std::string::npos ||
            rn.find("swrast") != std::string::npos ||
            rn.find("swiftshader") != std::string::npos ||
            rn.find("software") != std::string::npos ||
            rn.find("basic render") != std::string::npos;
        auto envOn = [](const char* name) {
            const char* e = std::getenv(name);
            return e && e[0] && e[0] != '0';
        };
        const bool force = envOn("XYO_GPU_SOFTWARE") ||
                           envOn("XYO_GPU_FORCE") || envOn("XYO_TEST_GPU");
        if (software && !force) {
            gpuSwState_ = 2;
            if (std::getenv("XYO_GPU_DEBUG"))
                std::fprintf(stderr,
                             "gpu exec: software OpenGL (%s); CPU fallback "
                             "(set XYO_GPU_SOFTWARE=1 to force)\n",
                             gr);
        } else {
            gpuSwState_ = 1;
        }
    } else {
        gpuSwState_ = 1;
    }
    if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    return gpuSwState_ != 2;
}

bool SdlRenderer::initGlCompute() { return false; }
bool SdlRenderer::penUploadGpu() { return false; }

#endif // XYO_PEN_GL

#if !defined(XYO_PEN_GL)
bool SdlRenderer::gpuExecParallel(gpu::ExecRequest&) { return false; }
bool SdlRenderer::gpuExecNative(gpu::NativeRequest&) { return false; }
void SdlRenderer::getFenceRect(int, double out[4]) const {
    out[0] = -stageW_ / 2.0; out[1] = stageW_ / 2.0;
    out[2] = -stageH_ / 2.0; out[3] = stageH_ / 2.0;
}
#endif

namespace {
// Shared by the generic stroke and the GPU point specialization. The offset
// depends on the original double diameter, not its float-rounded width.
inline bool penOrigin(double diameter, double x, double y,
                      float& width, float& fx, float& fy) {
    double d = diameter;
    if (!(d > 0.0) && !(d < 0.0)) d = 1.0;
    width = static_cast<float>(d);
    if (!std::isfinite(width) || width < 0.0f) return false;
    const double offset = (d == 1.0 || d == 3.0) ? 0.5 : 0.0;
    fx = static_cast<float>(x + offset);
    fy = static_cast<float>(y + offset);
    return std::isfinite(fx) && std::isfinite(fy);
}
}

void SdlRenderer::penStroke(const float rgba[4], double diameter,
                            double x0, double y0, double x1, double y1) {
    if (g_penSkip) return;
    ++g_penProf.strokes;
    struct PenGuard {
        bool on;
        bool raster = false;
        std::chrono::steady_clock::time_point t0;
        uint64_t px = 0;
        PenGuard() : on(g_penProfOn) {
            if (on) t0 = std::chrono::steady_clock::now();
        }
        ~PenGuard() {
            if (!on) return;
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0)
                                  .count();
            g_penProf.strokeMs += ms;
            g_penProf.rasterPx += px;
            if (raster) g_penProf.rasterMs += ms;
        }
    } penGuard;
    if (g_penLog)
        std::fprintf(stderr, "PEN d=%.6f (%.6f,%.6f)->(%.6f,%.6f) a=%.3f\n",
                     diameter, x0, y0, x1, y1, double(rgba[3]));
    // XYO_PENTRACE=<path>: 実プロジェクトのストローク列をベンチ用に保存する。
    // 形式: d x0 y0 x1 y1 r g b a（1 行 1 ストローク）
    FILE* traceF = g_penTrace;
    if (traceF)
        std::fprintf(traceF,
                     "%.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f\n",
                     diameter, x0, y0, x1, y1, double(rgba[0]),
                     double(rgba[1]), double(rgba[2]), double(rgba[3]));
    float width, fx0, fy0;
    if (!penOrigin(diameter, x0, y0, width, fx0, fy0)) return;
    float fdx = static_cast<float>(x1 - x0);
    float fdy = static_cast<float>(y1 - y0);
    if (!std::isfinite(fdx) || !std::isfinite(fdy)) return;
    if (penGpu()) {
        // GPU 経路の L は float で十分（hypotf の PLT 呼び出しを避ける。
        // 入力は ±数百 px なので sqrt でオーバーフローしない）。
        const float fL = __builtin_sqrtf(fdx * fdx + fdy * fdy);
        if (!std::isfinite(fL)) return;
        penStrokeGpu(rgba, static_cast<float>(width), fx0, fy0, fdx, fdy, fL);
        return;
    }
    double dx = double(fdx), dy = -double(fdy);
    double L = double(static_cast<float>(std::hypot(x1 - x0, y1 - y0)));
    if (!std::isfinite(L)) return;
    // CPU ラスタ: 逆順合成バッチへ積む（auto ではフラッシュ時に方式選択）。
    PenRec rec;
    rec.rgba[0] = rgba[0]; rec.rgba[1] = rgba[1];
    rec.rgba[2] = rgba[2]; rec.rgba[3] = rgba[3];
    rec.width = static_cast<float>(width);
    rec.fx0 = fx0; rec.fy0 = fy0; rec.fdx = fdx; rec.fdy = fdy;
    rec.L = static_cast<float>(L);
    // 適応判定: probe 中は即時ラスタしつつ被覆統計を取る。オーバードローが
    // 高いと分かったら遅延バッチ（逆順合成）へ切り替える。低ければ即時の
    // まま（バッチのオーバーヘッドを払わない）。順序はどちらでも保たれる。
    penRcEnv();
    // 少数本は即時ラスタ（遅延の利得がなく、微小描画・テストの同期性を
    // 保つ）。一定本数を超えたらバッチへ切り替え、フラッシュ時に
    // オーバードロー推定で逆順合成か前向き合成を選ぶ。
    if (penRcMode_ == 1 ||
        (penRcMode_ != 0 && penImmediate_ >= kPenBatchStart)) {
        penBatchPush(rec);
        return;
    }
    ++penImmediate_;
    penGuard.raster = true;
    penStrokeRaster(rec);
}

// CPU ラスタ本体（前向き逐次合成）。引数は penStroke で正規化済み。
void SdlRenderer::penStrokeRaster(const PenRec& rec) {
    const float* rgba = rec.rgba;
    const double width = double(rec.width) * penScale_;
    const float fx0 = rec.fx0, fy0 = rec.fy0;
    const float fdx = rec.fdx, fdy = rec.fdy;
    double dx = double(fdx), dy = -double(fdy);
    double L = double(rec.L) * penScale_;
    const double eps = double(static_cast<float>(1e-3));
    double basisX = (std::abs(dx) < eps && std::abs(dy) < eps) ? eps : dx;
    double denom = std::max(L, eps);
    double nx = basisX / denom, ny = dy / denom;
    double nn = nx * nx + ny * ny;
    if (!std::isfinite(nx) || !std::isfinite(ny) || !(nn > 0.0) ||
        !std::isfinite(nn)) return;
    double inv = 1.0 / nn;
    double ax = stageX(double(fx0)) * penScale_;
    double ay = stageY(double(fy0)) * penScale_;
    double bx = ax + nx * L, by = ay + ny * L;
    double radius = width * 0.5;
    double support = (radius + 0.5) * std::hypot(nx, ny);
    if (!std::isfinite(inv) || !std::isfinite(bx) || !std::isfinite(by) ||
        !std::isfinite(support)) return;
    double xlo = std::min(ax, bx) - support - 0.5;
    double xhi = std::max(ax, bx) + support - 0.5;
    double ylo = std::min(ay, by) - support - 0.5;
    double yhi = std::max(ay, by) + support - 0.5;
    if (xhi < 0.0 || xlo >= double(penW_) || yhi < 0.0 ||
        ylo >= double(penH_)) return;
    int ix0 = static_cast<int>(std::ceil(std::max(0.0, xlo)));
    int ix1 = static_cast<int>(
        std::floor(std::min(double(penW_ - 1), xhi)));
    int iy0 = static_cast<int>(std::ceil(std::max(0.0, ylo)));
    int iy1 = static_cast<int>(
        std::floor(std::min(double(penH_ - 1), yhi)));
    if (ix0 > ix1 || iy0 > iy1) return;

    if (dx == 0.0 && dy == 0.0 && width <= 8.0) {
        double fracX = ax - std::floor(ax);
        double fracY = ay - std::floor(ay);
        PenKernel* k = nullptr;
        for (PenKernel& e : penKernels_)
            if (e.width == width && e.fx == fracX && e.fy == fracY) {
                k = &e;
                break;
            }
        if (!k) {
            k = &penKernels_[penKernelNext_];
            penKernelNext_ = (penKernelNext_ + 1) % 8;
            k->width = width;
            k->fx = fracX;
            k->fy = fracY;
            k->n = 0;
            for (int oy = -4; oy <= 4; ++oy)
                for (int ox = -4; ox <= 4; ++ox) {
                    double dist = std::hypot(ox + 0.5 - fracX,
                                             oy + 0.5 - fracY);
                    double cov = std::clamp(radius + 0.5 - dist, 0.0, 1.0);
                    if (cov <= 0.0) continue;
                    k->ox[k->n] = static_cast<int8_t>(ox);
                    k->oy[k->n] = static_cast<int8_t>(oy);
                    k->cov[k->n] = static_cast<float>(cov);
                    ++k->n;
                }
        }
        int cx = static_cast<int>(std::floor(ax));
        int cy = static_cast<int>(std::floor(ay));
        for (int i = 0; i < k->n; ++i) {
            int x = cx + k->ox[i], y = cy + k->oy[i];
            if (x < 0 || y < 0 || x >= penW_ || y >= penH_) continue;
            penBlendPremult(
                &penPx_[(static_cast<size_t>(y) * penW_ + x) * 4], rgba,
                k->cov[i]);
        }
        return;
    }

    // --- ストローク単位でホイストしたブレンド定数 ---
    // 被覆率 1 の内部ピクセルでは sa はストローク色 alpha のみで決まる
    // ため、penBlendPremult と同じ式をここで事前計算する。
    const double sa1 = std::clamp(double(rgba[3]), 0.0, 1.0);
    const double om1 = 1.0 - sa1;
    const double srcR = std::clamp(double(rgba[0]), 0.0, 1.0) * sa1 * 255.0;
    const double srcG = std::clamp(double(rgba[1]), 0.0, 1.0) * sa1 * 255.0;
    const double srcB = std::clamp(double(rgba[2]), 0.0, 1.0) * sa1 * 255.0;
    const double sa255 = sa1 * 255.0;
    const bool solid = sa1 >= 1.0;
    const uint8_t sr8 = static_cast<uint8_t>(
        std::lround(std::clamp(double(rgba[0]), 0.0, 1.0) * 255.0));
    const uint8_t sg8 = static_cast<uint8_t>(
        std::lround(std::clamp(double(rgba[1]), 0.0, 1.0) * 255.0));
    const uint8_t sb8 = static_cast<uint8_t>(
        std::lround(std::clamp(double(rgba[2]), 0.0, 1.0) * 255.0));
    // cov>=1 確定ピクセルのブレンド（penBlendPremult(cov=1) と同一式）
    auto blendFull = [&](uint8_t* p) {
        if (solid) {
            p[0] = sr8; p[1] = sg8; p[2] = sb8; p[3] = 255;
            return;
        }
        p[0] = penTo255(srcR + p[0] * om1);
        p[1] = penTo255(srcG + p[1] * om1);
        p[2] = penTo255(srcB + p[2] * om1);
        p[3] = penTo255(sa255 + p[3] * om1);
    };

    const double D = radius + 0.5;    // cov>0 になる半径
    const double Di = radius - 0.5;   // cov>=1 になる半径
    const double Di2 = Di * Di;

    if (dx == 0.0 && dy == 0.0) {
        // ドット（width>8）: スキャンライン円充填。
        // 行ごとに 1 回の sqrt で横幅を求め、内部ピクセルは
        // 二乗距離比較のみ（hypot 不要）。
        const double D2 = D * D;
        for (int y = iy0; y <= iy1; ++y) {
            const double dyc = y + 0.5 - ay;
            const double dyy = dyc * dyc;
            if (dyy > D2) continue;
            const double hx = std::sqrt(D2 - dyy);
            const int rx0 = static_cast<int>(std::ceil(
                std::max(0.0, ax - hx - 0.5)));
            const int rx1 = static_cast<int>(std::floor(
                std::min(double(penW_ - 1), ax + hx - 0.5)));
            if (g_penProfOn) g_penProf.rasterPx += uint64_t(rx1 - rx0 + 1);
            uint8_t* row =
                &penPx_[(static_cast<size_t>(y) * penW_) * 4];
            for (int x = rx0; x <= rx1; ++x) {
                const double dxc = x + 0.5 - ax;
                const double d2 = dxc * dxc + dyy;
                if (d2 <= Di2) {
                    blendFull(row + static_cast<size_t>(x) * 4);
                    continue;
                }
                const double cov = D - std::sqrt(d2);  // 0<cov<1
                if (cov > 0.0)
                    penBlendPremult(row + static_cast<size_t>(x) * 4,
                                    rgba, cov);
            }
        }
        return;
    }

    // カプセル（線分）: 本体区間 (0<=along<=L) の距離は |perp| のみ。
    // hypot は両端の丸キャップ部にだけ必要。
    for (int y = iy0; y <= iy1; ++y) {
        const double dY = y + 0.5 - ay;
        double dX = ix0 + 0.5 - ax;   // +1 刻みは double で厳密
        if (g_penProfOn) g_penProf.rasterPx += uint64_t(ix1 - ix0 + 1);
        uint8_t* row = &penPx_[(static_cast<size_t>(y) * penW_) * 4];
        for (int x = ix0; x <= ix1; ++x, dX += 1.0) {
            const double along = (nx * dX + ny * dY) * inv;
            const double perp = (-ny * dX + nx * dY) * inv;
            const double al = along - std::clamp(along, 0.0, L);
            const double d2 = al * al + perp * perp;
            // dist <= Di → cov>=1 を二乗比較で先判定（内部ピクセルは
            // sqrt/hypot 不要）
            if (Di >= 0.0 && d2 <= Di2) {
                blendFull(row + static_cast<size_t>(x) * 4);
                continue;
            }
            // 本体区間は dist=|perp|（hypot(0,perp) と厳密に同一）、
            // キャップ部だけ hypot。
            const double dist = (along >= 0.0 && along <= L)
                ? std::fabs(perp) : std::hypot(al, perp);
            const double cov = D - dist;
            if (cov <= 0.0) continue;
            penBlendPremult(row + static_cast<size_t>(x) * 4, rgba,
                            std::min(cov, 1.0));
        }
    }
}


// ================================================ 遅延バッチ / 逆順合成 ======
// 逆順合成の実体。penPx_ の現在内容を「最古の層」として扱い、新規ストロークを
// 新しい順に (T,P) 半群で合成する。T が閾値を下回った画素は以降の（古い）
// ストロークの寄与が無視できるためスキップし、行内の全画素が閾値を下回れば
// その行ごとスキップする（幾何計算も省く）。
void SdlRenderer::penRasterReverse() {
    const int W = penW_, H = penH_;
    if (W <= 0 || H <= 0 || penBatch_.empty()) return;
    const size_t np = size_t(W) * size_t(H);
    const float eps = penRcEps_;
    if (penAcc_.size() != np * 4) penAcc_.assign(np * 4, 0.0f);
    else std::fill(penAcc_.begin(), penAcc_.end(), 0.0f);
    for (size_t i = 3; i < penAcc_.size(); i += 4) penAcc_[i] = 1.0f;
    if (penRowOpen_.size() != size_t(H)) penRowOpen_.assign(size_t(H), 0);
    for (int y = 0; y < H; ++y) penRowOpen_[y] = W;

    const double epsG = double(static_cast<float>(1e-3));
    for (size_t si = penBatch_.size(); si-- > 0;) {
        const PenRec& rec = penBatch_[si];
        const float* rgba = rec.rgba;
        const float a1 = std::clamp(rgba[3], 0.0f, 1.0f);
        if (a1 <= 0.0f) continue;
        const float cr = std::clamp(rgba[0], 0.0f, 1.0f);
        const float cg = std::clamp(rgba[1], 0.0f, 1.0f);
        const float cb = std::clamp(rgba[2], 0.0f, 1.0f);
        const double width = double(rec.width) * penScale_;
        double dx = double(rec.fdx), dy = -double(rec.fdy);
        double L = double(rec.L) * penScale_;
        double basisX =
            (std::abs(dx) < epsG && std::abs(dy) < epsG) ? epsG : dx;
        double denom = std::max(L, epsG);
        double nx = basisX / denom, ny = dy / denom;
        double nn = nx * nx + ny * ny;
        if (!(nn > 0.0) || !std::isfinite(nn)) continue;
        double inv = 1.0 / nn;
        double ax = stageX(double(rec.fx0)) * penScale_;
        double ay = stageY(double(rec.fy0)) * penScale_;
        double bx = ax + nx * L, by = ay + ny * L;
        double radius = width * 0.5;
        double support = (radius + 0.5) * std::hypot(nx, ny);
        if (!std::isfinite(support)) continue;
        double xlo = std::min(ax, bx) - support - 0.5;
        double xhi = std::max(ax, bx) + support - 0.5;
        double ylo = std::min(ay, by) - support - 0.5;
        double yhi = std::max(ay, by) + support - 0.5;
        if (xhi < 0.0 || xlo >= double(W) || yhi < 0.0 ||
            ylo >= double(H)) continue;
        int ix0 = static_cast<int>(std::ceil(std::max(0.0, xlo)));
        int ix1 = static_cast<int>(
            std::floor(std::min(double(W - 1), xhi)));
        int iy0 = static_cast<int>(std::ceil(std::max(0.0, ylo)));
        int iy1 = static_cast<int>(
            std::floor(std::min(double(H - 1), yhi)));
        if (ix0 > ix1 || iy0 > iy1) continue;
        const double D = radius + 0.5;
        for (int y = iy0; y <= iy1; ++y) {
            int32_t open = penRowOpen_[size_t(y)];
            if (open <= 0) continue;   // 行シール: 幾何計算ごとスキップ
            const double dY = y + 0.5 - ay;
            double dX = ix0 + 0.5 - ax;
            float* row = &penAcc_[size_t(y) * size_t(W) * 4];
            for (int x = ix0; x <= ix1; ++x, dX += 1.0) {
                float* acc = row + size_t(x) * 4;
                const float T = acc[3];
                if (T < eps) continue;
                const double along = (nx * dX + ny * dY) * inv;
                const double perp = (-ny * dX + nx * dY) * inv;
                const double al = along - std::clamp(along, 0.0, L);
                const double dist =
                    (al == 0.0) ? std::fabs(perp)
                                : std::hypot(al, perp);
                const double cov = D - dist;
                if (cov <= 0.0) continue;
                const float a =
                    a1 * float(std::min(cov, 1.0));
                const float Tn = T * (1.0f - a);
                const float w = T * a;
                acc[0] += w * cr;
                acc[1] += w * cg;
                acc[2] += w * cb;
                acc[3] = Tn;
                if (Tn < eps && --open <= 0) {
                    // 以降の（古い）ストロークはこの行に寄与しない。
                    // 残りは T<eps 判定でスキップされる。
                }
            }
            penRowOpen_[size_t(y)] = open;
        }
    }
    // F = A + T * B（B = 既存層）。premultiplied RGBA8 で書き戻す。
    for (size_t i = 0; i < np; ++i) {
        const float T = penAcc_[i * 4 + 3];
        const uint8_t* b = &penPx_[i * 4];
        const float br = float(b[0]) * (1.0f / 255.0f);
        const float bg = float(b[1]) * (1.0f / 255.0f);
        const float bb = float(b[2]) * (1.0f / 255.0f);
        penPx_[i * 4 + 0] =
            penTo255(double(penAcc_[i * 4 + 0] + T * br) * 255.0);
        penPx_[i * 4 + 1] =
            penTo255(double(penAcc_[i * 4 + 1] + T * bg) * 255.0);
        penPx_[i * 4 + 2] =
            penTo255(double(penAcc_[i * 4 + 2] + T * bb) * 255.0);
        // alpha も合成する: a = (1-T) + T * a_B。T=1（未被覆）で
        // alpha_B を保つ（1-T だけだと既存層の alpha を消してしまう）。
        penPx_[i * 4 + 3] = penTo255(
            double((1.0f - T) + T * (float(b[3]) * (1.0f / 255.0f))) *
            255.0);
    }
    penDirty_ = true;
}

void SdlRenderer::penRcEnv() {
    if (penRcInit_) return;
    penRcInit_ = true;
    const char* e = std::getenv("XYO_PEN_RC");
    if (e && e[0] == '0' && e[1] == '\0') penRcMode_ = 0;
    else if (e && e[0] == '1' && e[1] == '\0') penRcMode_ = 1;
    else penRcMode_ = -1;
    if (const char* v = std::getenv("XYO_PEN_EPS")) {
        const double d = std::atof(v);
        if (d > 0.0 && d < 1.0) penRcEps_ = float(d);
    }
}

void SdlRenderer::penBatchPush(const PenRec& r) {
    penRcEnv();
    if (penRcMode_ == 0) {   // 明示的に前向き固定
        penStrokeRaster(r);
        return;
    }
    if (penBatch_.capacity() == 0) penBatch_.reserve(4096);
    penBatch_.push_back(r);
    const double rad = double(r.width) * 0.5;
    penBatchArea_ += double(r.L) * double(r.width) +
                     3.141592653589793 * rad * rad;
    {   // バッチ AABB（平均オーバードロー推定用）。タイル走査より安い。
        const double ex = stageX(double(r.fx0) + double(r.fdx));
        const double ey = stageY(double(r.fy0) + double(r.fdy));
        const double sx = stageX(double(r.fx0));
        const double sy = stageY(double(r.fy0));
        const double m = rad + 1.0;
        penBatchBx0_ = std::min(penBatchBx0_, std::min(sx, ex) - m);
        penBatchBy0_ = std::min(penBatchBy0_, std::min(sy, ey) - m);
        penBatchBx1_ = std::max(penBatchBx1_, std::max(sx, ex) + m);
        penBatchBy1_ = std::max(penBatchBy1_, std::max(sy, ey) + m);
    }
    // バッチ上限（ヒープ保護）: 面積 12 画面分 or 40 万本
    if (penBatch_.size() >= 400000u ||
        penBatchArea_ > 12.0 * double(penW_) * double(penH_))
        penFlushCpuBatch();
}

void SdlRenderer::penFlushCpuBatch() {
    if (penBatch_.empty()) return;
    PenTimer t(&g_penProf.rasterMs, true);
    bool rc;
    if (penRcMode_ == 1) rc = true;
    else if (penRcMode_ == 0) rc = false;
    else {
        // 被覆面積の合計 / バッチ AABB。狭い領域への高密度描画ほど大きく
        // なる（画面全体に対する比率だと密な局所描画を過小評価する）。
        const double bw = std::max(1.0, penBatchBx1_ - penBatchBx0_);
        const double bh = std::max(1.0, penBatchBy1_ - penBatchBy0_);
        const double overlap = penBatchArea_ / (bw * bh);
        const double avgArea =
            penBatchArea_ / double(std::max<size_t>(1, penBatch_.size()));
        // 逆順合成が勝つ条件（実測から）:
        //  - 重なりが深い（同じ画素を何度も塗る）
        //  - 1 本が小さい（ストローク毎の固定費が支配的で、逆順合成の
        //    単純なカプセル評価＋一括書き戻しの方が安い）
        // 長い線を 1 回ずつ引くだけ（三角形塗りつぶし等）は前向きが速い。
        rc = penBatch_.size() >= 64u &&
             (overlap >= 4.0 || avgArea < 64.0);
        if (std::getenv("XYO_PEN_RC_DEBUG"))
            std::fprintf(stderr,
                         "pen adapt: n=%zu area=%.0f bbox=%.0fx%.0f "
                         "overlap=%.2f avg=%.1f -> %s\n",
                         penBatch_.size(), penBatchArea_, bw, bh, overlap,
                         avgArea, rc ? "reverse" : "forward");
    }
    if (rc) {
        penRasterReverse();
        ++penRcFlushes_;
        if (std::getenv("XYO_PEN_RC_DEBUG"))
            std::fprintf(stderr, "pen flush RC n=%zu area=%.0f\n",
                         penBatch_.size(), penBatchArea_);
    } else {
        for (const PenRec& r : penBatch_) penStrokeRaster(r);
        ++penFwdFlushes_;
    }
    penBatch_.clear();
    penBatchArea_ = 0;
    penImmediate_ = 0;
    penBatchBx0_ = penBatchBy0_ = 1e30;
    penBatchBx1_ = penBatchBy1_ = -1e30;
}

void SdlRenderer::penPoint(int skin, const float rgba[4], double diameter,
                           double x, double y) {
    if (skin != penSkinId_) return;
    penEnsure();
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    if (dlssPenReplayValid_) {
        if (g_penSkip ||
            dlssPenReplayStrokes_.size() == render::kDlssPenReplayMaxStrokes ||
            !std::isfinite(diameter) || !std::isfinite(x) ||
            !std::isfinite(y) || std::abs(x)>1e6 || std::abs(y)>1e6) {
            dlssPenReplayValid_ = false;
            dlssPenReplayStrokes_.clear();
        } else {
            dlssPenReplayStrokes_.push_back({
                {rgba[0],rgba[1],rgba[2],rgba[3]},
                float(diameter),float(x),float(y),float(x),float(y)});
        }
    }
#endif
#if defined(XYO_PEN_GL)
    // penDown-heavy projects (3D2) submit one point per pixel. Keep that path
    // out of generic line/CPU-raster prologues, delta validation and sqrt.
    // Diagnostics deliberately retain the fully instrumented generic path.
    if (penGpu() && glPen_->useRecords && !g_penPointGeneric) {
        ++g_penProf.strokes;
        float width, fx, fy;
        if (penOrigin(diameter, x, y, width, fx, fy))
            penAppendRecord(rgba, width, fx, fy, 0.0f, 0.0f, 0.0f);
    } else
#endif
        penStroke(rgba, diameter, x, y, x, y);
    penDirty_ = true;
}

void SdlRenderer::penLine(int skin, const float rgba[4], double diameter,
                          double x0, double y0, double x1, double y1) {
    if (skin != penSkinId_) return;
    penEnsure();
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    if (dlssPenReplayValid_) {
        if (g_penSkip ||
            dlssPenReplayStrokes_.size() == render::kDlssPenReplayMaxStrokes ||
            !std::isfinite(diameter) || !std::isfinite(x0) ||
            !std::isfinite(y0) || !std::isfinite(x1) ||
            !std::isfinite(y1) || std::abs(x0)>1e6 || std::abs(y0)>1e6 ||
            std::abs(x1)>1e6 || std::abs(y1)>1e6) {
            dlssPenReplayValid_ = false;
            dlssPenReplayStrokes_.clear();
        } else {
            dlssPenReplayStrokes_.push_back({
                {rgba[0],rgba[1],rgba[2],rgba[3]},
                float(diameter),float(x0),float(y0),float(x1),float(y1)});
        }
    }
#endif
    penStroke(rgba, diameter, x0, y0, x1, y1);
    penDirty_ = true;
}


bool SdlRenderer::capturePen(std::vector<uint8_t>& pixels) {
    pixels.clear();
    if (!penTex_) return true;
    penFlushCpuBatch();
    penSyncCpu();
    if (penPx_.size() != size_t(penW_) * size_t(penH_) * 4) return false;
    pixels = penPx_;
    return true;
}

bool SdlRenderer::restorePen(const std::vector<uint8_t>& pixels) {
    if (pixels.empty()) return true;
    penEnsure();
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    dlssPenReplayValid_ = false;
    dlssPenReplayStrokes_.clear();
#endif
    if (!penTex_ || pixels.size() != size_t(penW_) * size_t(penH_) * 4)
        return false;
    penBatch_.clear();
    penPx_ = pixels;
    penDirty_ = true;
#if defined(XYO_PEN_GL)
    if (penGpu()) {
        // A fresh GL FBO has no queued geometry. Synchronize the restored
        // top-down premultiplied pixels to the bottom-up GL texture.
        if (SDL_GL_MakeCurrent(window_, glPen_->ctx) != 0) return false;
        const size_t row = size_t(penW_) * 4;
        std::vector<uint8_t> flipped(pixels.size());
        for (int y = 0; y < penH_; ++y)
            std::memcpy(flipped.data() + size_t(penH_ - 1 - y) * row,
                        pixels.data() + size_t(y) * row, row);
        glBindTexture(GL_TEXTURE_2D,
                      glPen_->interop ? glPen_->upTex : glPen_->tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, penW_, penH_,
                        GL_RGBA, GL_UNSIGNED_BYTE, flipped.data());
        glPen_->fboDirty = false;
        glPen_->sdlTexDirty = true;
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    }
#endif
    return true;
}

void SdlRenderer::penClear(int skin) {
    if (skin != penSkinId_) return;
    penEnsure();
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    // A clear establishes a complete replayable history. If no clear was
    // observed, preexisting/unknown pen contents cannot be reconstructed.
    static const bool replayEnabled = [] {
        const char* v=std::getenv("XYO_DLSS_PEN_PRIMITIVE_REPLAY");
        return v && v[0]=='1';
    }();
    dlssPenReplayValid_ = replayEnabled;
    dlssPenReplayStrokes_.clear();
#endif
    penBatch_.clear();   // 消去されるので未描画バッチは破棄
    penBatchArea_ = 0;
    penImmediate_ = 0;
    penBatchBx0_ = penBatchBy0_ = 1e30;
    penBatchBx1_ = penBatchBy1_ = -1e30;
#if defined(XYO_PEN_GL)
    if (penGpu()) {
        GlPen& g = *glPen_;
        g.vLen = 0;   // 先行ストロークは消去されるので描画不要
        g.ixLen = 0;
        g.recLen = 0;
        g.recStrokes = 0;
        g.fboDirty = false;
        g.sdlTexDirty = true;
        if (SDL_GL_MakeCurrent(window_, g.ctx) == 0) {
            glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
        }
    }
#endif
    std::fill(penPx_.begin(), penPx_.end(), 0);
    penDirty_ = true;
}

void SdlRenderer::penStamp(int skin, int drawableID) {
    if (g_penProfOn) ++g_penProf.stamps;
    PenTimer stampTimer(&g_penProf.stampMs);
    if (skin != penSkinId_) return;
    penEnsure();
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    // Stamps are arbitrary costume images, not stroke primitives.
    dlssPenReplayValid_ = false;
    dlssPenReplayStrokes_.clear();
#endif
    penFlushCpuBatch();   // CPU 遅延バッチを先に反映
    Drawable* d = drawableFor(drawableID);
    if (!d || !d->target) return;
    // scratch-render の penStamp は _drawThese(..., {ignoreVisibility: true})
    // なので、隠したスプライトでもスタンプは描かれる。ghost は
    // スプライト描画と同じく適用される（ghost 100 なら何も残らない）。
    const Skin* s = skinForTarget(d->target);
    if (!s) return;
#if defined(XYO_PEN_GL)
    if (penStampGpu(*d, *s)) return;
#endif
    penSyncCpu();   // GPU unavailable: use exact CPU pixel sampling
    double b[4];
    getDrawableBounds(drawableID, b);
    int x0 = std::clamp(int(std::floor(
        stageX(std::min(b[0], b[1])) * penScale_)), 0, penW_);
    int x1 = std::clamp(int(std::ceil(
        stageX(std::max(b[0], b[1])) * penScale_)), 0, penW_);
    int y0 = std::clamp(int(std::floor(
        stageY(std::max(b[2], b[3])) * penScale_)), 0, penH_);
    int y1 = std::clamp(int(std::ceil(
        stageY(std::min(b[2], b[3])) * penScale_)), 0, penH_);
    // A stamp samples one immutable costume and one transform for its
    // entire draw. Do not repeat skinForTarget(), xformFor(), effectKey(),
    // and renderedFor() on *every pixel* (hundreds of thousands of calls
    // per animated backdrop in ASTERIA). Keep exact Scratch centre sampling.
    Rendered rendered;
    const Rendered* rd = renderedFor(d->target, s, &rendered);
    DrawXform transform;
    if (!rd || !rd->px || !xformFor(*d, *s, transform)) return;
    const double size = d->target->size / 100.0;
    if (!std::isfinite(size) || size == 0.0) return;
    const double sx = s->scale;
    const double cx = transform.cx, cy = transform.cy;
    const double cs = transform.cos, sn = transform.sin;
    const double flip = transform.dirScaleX;
    const int width = rd->w, height = rd->h;
    const uint8_t* pixels = rd->px;
    const double invPenScale = 1.0 / penScale_;
    for (int y = y0; y < y1; ++y) {
        const double dy = (y + 0.5) * invPenScale - cy;
        for (int x = x0; x < x1; ++x) {
            const double dx = (x + 0.5) * invPenScale - cx;
            const double lx = (dx * cs + dy * sn) * flip;
            const double ly = -dx * sn + dy * cs;
            const double tx = (lx / size + s->rcx) * sx;
            const double ty = (ly / size + s->rcy) * sx;
            // Reject non-finite transformed coordinates before casting.
            if (!(tx >= 0.0 && tx < width && ty >= 0.0 && ty < height))
                continue;
            const int ix = static_cast<int>(std::floor(tx));
            const int iy = static_cast<int>(std::floor(ty));
            const uint8_t* px4 =
                pixels + (static_cast<size_t>(iy) * width + ix) * 4;
            uint8_t filtered[4];
            if (highQualityPen_ && penScale_ > 1.0) {
                // Match GL_LINEAR's texel-center interpolation. Interpolate
                // *premultiplied* channels to avoid transparent-edge halos.
                const double u = tx - 0.5, v = ty - 0.5;
                const int xa = std::clamp(int(std::floor(u)), 0, width - 1);
                const int ya = std::clamp(int(std::floor(v)), 0, height - 1);
                const int xb = std::min(xa + 1, width - 1);
                const int yb = std::min(ya + 1, height - 1);
                const double wx = std::clamp(u, 0.0, double(width - 1)) - xa;
                const double wy = std::clamp(v, 0.0, double(height - 1)) - ya;
                const auto sample = [&](int sx, int sy) {
                    return pixels + (size_t(sy) * width + sx) * 4;
                };
                const uint8_t* src[4] = {
                    sample(xa, ya), sample(xb, ya),
                    sample(xa, yb), sample(xb, yb)};
                const double weights[4] = {
                    (1.0-wx)*(1.0-wy), wx*(1.0-wy),
                    (1.0-wx)*wy, wx*wy};
                double a = 0.0, rgb[3] = {};
                for (int i = 0; i < 4; ++i) {
                    const double alpha = src[i][3] * weights[i];
                    a += alpha;
                    for (int c = 0; c < 3; ++c)
                        rgb[c] += src[i][c] * alpha;
                }
                filtered[3] = penTo255(a);
                for (int c = 0; c < 3; ++c)
                    filtered[c] = a > 0.0 ? penTo255(rgb[c] / a) : 0;
                px4 = filtered;
            }
            if (px4[3] < 10) continue;
            penBlendPx(x, y, px4);
        }
    }
#if defined(XYO_PEN_GL)
    // CPU 側のスタンプ結果を FBO へ戻して同期を保つ。
    // penPx_ は top-down、FBO は GL 座標（bottom-up）なので行反転する。
    if (penGpu() && SDL_GL_MakeCurrent(window_, glPen_->ctx) == 0) {
        const size_t row = static_cast<size_t>(penW_) * 4;
        std::vector<uint8_t> flip(row * penH_);
        for (int y = 0; y < penH_; ++y)
            std::memcpy(&flip[static_cast<size_t>(penH_ - 1 - y) * row],
                        &penPx_[static_cast<size_t>(y) * row], row);
        glBindTexture(GL_TEXTURE_2D,
                      glPen_->interop ? glPen_->upTex : glPen_->tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, penW_, penH_, GL_RGBA,
                        GL_UNSIGNED_BYTE, flip.data());
        glPen_->sdlTexDirty = true;
        if (sdlGlCtx_) SDL_GL_MakeCurrent(window_, sdlGlCtx_);
    }
#endif
    penDirty_ = true;
}

// ================================================================ 描画 ===

void SdlRenderer::draw() {
    if (std::getenv("XYO_DLSS_REAL_DEBUG")) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            std::fprintf(stderr,
                "[real DLSS] draw(): renderer=%s, profile=%d, "
                "stage rect=%dx%d, render scale=%.3f, enabled=%d\n",
                renderer_ ? "yes" : "no",
                int(profileActive_), stageRect_.w, stageRect_.h,
                renderScale_,
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
                int(realDlssEnabled_));
#else
                0);
#endif
        }
    }
    if (!renderer_) return;
    if (embedded_ && (stageRect_.w <= 0 || stageRect_.h <= 0)) return;
    RenderProfileTimer timing(profileActive_, frameProfile_.drawMs);
    PenTimer pdraw(&g_penProf.drawMs, true);
    ++g_penProf.frames;
    if (!embedded_) {
        SDL_SetRenderDrawColor(renderer_, 0x6e, 0x80, 0x8f, 255);
        SDL_RenderClear(renderer_);
    } else {
        // 埋め込み: ステージ領域へだけ描く（周囲の UI を上書きしない）
        SDL_Rect clip{stageRect_.x, stageRect_.y, stageRect_.w,
                      stageRect_.h};
        SDL_RenderSetClipRect(renderer_, &clip);
    }
    // DLSS-equivalent: stage content at reduced internal resolution, then
    // reconstructed at display resolution. Bubbles/ask/monitors stay native.
    if (renderScale_ < 0.999 && stageRect_.w > 0 && stageRect_.h > 0)
        drawScaledStage();
    else
        drawStageContent();

    std::vector<Drawable*> order;
    order.reserve(drawables_.size());
    for (auto& [id, d] : drawables_) order.push_back(&d);
    std::sort(order.begin(), order.end(), [](const Drawable* a,
                                             const Drawable* b) {
        return a->order < b->order;
    });
    for (Drawable* d : order)
        if (d->group == "sprite" && d->target && d->target->visible &&
            !d->target->bubbleText.empty())
            drawBubble(d->target);
    // Scratch ではモニタはステージ canvas の上に載る HTML オーバーレイ
    // なので、green flag/stop や ask バーより後に描く。
    drawAskBar();
    if (!embedded_) drawUiChrome();
    drawMonitors();
    if (embedded_) SDL_RenderSetClipRect(renderer_, nullptr);
    if (frameCapture_) frameCapture_();
    if (!embedded_) {
        RenderProfileTimer timingPresent(profileActive_, frameProfile_.presentMs);
        PenTimer ppres(&g_penProf.presentMs, true);
        SDL_RenderPresent(renderer_);
    }
}

static SDL_Rect sdlRect(const IRect& r) {
    return {r.x, r.y, r.w, r.h};
}

void SdlRenderer::drawStageContent() {
    drawStageArea();

    // 描画順: backdrop → pen → sprites（order 昇順）
    std::vector<Drawable*> order;
    order.reserve(drawables_.size());
    for (auto& [id, d] : drawables_) order.push_back(&d);
    std::sort(order.begin(), order.end(), [](const Drawable* a,
                                             const Drawable* b) {
        return a->order < b->order;
    });
    for (Drawable* d : order)
        if (d->group == "backdrop") drawDrawable(*d);
    drawPenLayer();
    for (Drawable* d : order)
        if (d->group == "sprite") drawDrawable(*d);
}

void SdlRenderer::ensureStageTarget(int w, int h) {
    if (stageTarget_ && stageTargetW_ == w && stageTargetH_ == h) return;
    releaseStageTarget();
    stageTarget_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                     SDL_TEXTUREACCESS_TARGET, w, h);
    if (!stageTarget_) return;
    stageTargetW_ = w;
    stageTargetH_ = h;
    SDL_SetTextureBlendMode(stageTarget_, SDL_BLENDMODE_NONE);
    if (glUpscale_) glUpscale_->reset();
}

void SdlRenderer::releaseStageTarget() {
    if (stageTarget_) SDL_DestroyTexture(stageTarget_);
    stageTarget_ = nullptr;
    stageTargetW_ = stageTargetH_ = 0;
}

void SdlRenderer::drawScaledStage() {
    if (!glUpscale_) glUpscale_ = std::make_unique<GlUpscale>();
    if (!glUpscale_->available(renderer_)) {
        // Software / Emscripten renderers have no filtered upscale pass; an
        // extra full-window blit is slower than drawing directly, so keep the
        // legacy exact path instead of a costlier low-resolution one.
        drawStageContent();
        return;
    }
    // Renderer output pixels per window point (HiDPI). Embedded mode draws
    // into an editor-owned texture whose pixels already equal stageRect_.
    double pixelScale = 1.0;
    if (!embedded_ && renderer_ && window_) {
        int rw = 0, rh = 0, ww = 0, wh = 0;
        SDL_GetRendererOutputSize(renderer_, &rw, &rh);
        SDL_GetWindowSize(window_, &ww, &wh);
        if (rw > 0 && rh > 0 && ww > 0 && wh > 0)
            pixelScale = std::max(1.0, std::min(double(rw) / ww,
                                               double(rh) / wh));
    }
    const int iw = std::max(1, static_cast<int>(std::lround(
        stageRect_.w * pixelScale * renderScale_)));
    const int ih = std::max(1, static_cast<int>(std::lround(
        stageRect_.h * pixelScale * renderScale_)));
    ensureStageTarget(iw, ih);
    if (!stageTarget_) {
        drawStageContent();   // allocation failure: exact path
        return;
    }

    SDL_Texture* previous = SDL_GetRenderTarget(renderer_);
    SDL_RenderSetClipRect(renderer_, nullptr);
    if (SDL_SetRenderTarget(renderer_, stageTarget_) != 0) {
        SDL_SetRenderTarget(renderer_, previous);
        if (embedded_) {
            SDL_Rect clip{stageRect_.x, stageRect_.y, stageRect_.w,
                          stageRect_.h};
            SDL_RenderSetClipRect(renderer_, &clip);
        }
        drawStageContent();
        return;
    }
    const IRect saved = stageRect_;
    stageRect_ = IRect{0, 0, iw, ih};
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    static const bool temporalJitterEnabled = [] {
        const char* jitter = std::getenv("XYO_DLSS_RASTER_JITTER");
        const char* flow = std::getenv("XYO_DLSS_OPTICAL_FLOW");
        const char* temporal = std::getenv("XYO_DLSS_TEMPORAL");
        return jitter && jitter[0] == '1' &&
               flow && flow[0] == '1' &&
               temporal && temporal[0] == '1';
    }();
    const bool jittered = realDlssEnabled_ && temporalJitterEnabled;
    if (jittered && (iw != dlssJitterW_ || ih != dlssJitterH_)) {
        dlssJitterFrame_ = 0;
        previousDlssJitter_ = {};
        dlssJitterMotionGate_.reset();
        dlssJitterW_ = iw;
        dlssJitterH_ = ih;
    }
    static const bool adaptiveJitter = [] {
        const char* flag = std::getenv("XYO_DLSS_ADAPTIVE_JITTER");
        return flag && flag[0] == '1';
    }();
    bool allowJitter = jittered;
    if (jittered && adaptiveJitter) {
        std::vector<render::DlssJitterSubject> samples;
        samples.reserve(drawables_.size());
        const double sx = double(iw) / stageW_;
        const double sy = double(ih) / stageH_;
        for (const auto& [id, drawable] : drawables_) {
            const Target* t = drawable.target;
            if (!t || drawable.group != "sprite" || !t->visible ||
                t->effects.get("ghost") >= 100.0)
                continue;
            samples.push_back({
                drawable.id, float(stageX(t->x) * sx),
                float(stageY(t->y) * sy), float(t->size),
                float(t->direction), t->currentCostume});
        }
        static const float threshold = [] {
            if (const char* raw = std::getenv("XYO_DLSS_JITTER_MAX_MOTION")) {
                const float v = std::strtof(raw, nullptr);
                if (std::isfinite(v) && v >= 0.1f && v <= 32.0f) return v;
            }
            return 3.0f;
        }();
        allowJitter = dlssJitterMotionGate_.update(samples, iw, ih,
                                                   threshold);
        if (!allowJitter && std::getenv("XYO_DLSS_REAL_DEBUG")) {
            static unsigned reported = 0;
            if (reported++ < 3)
                std::fprintf(stderr,
                    "[real DLSS] adaptive jitter skipped: fast sprite "
                    "motion, abrupt state or visibility change\n");
        }
    }
    const auto jitter = allowJitter
        ? render::dlssJitter(dlssJitterFrame_)
        : render::DlssJitterSample{};
    const auto previousJitter = previousDlssJitter_;
    stageRasterJitterX_ = jitter.x;
    stageRasterJitterY_ = jitter.y;
#endif
    drawStageContent();
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    // Debug-only pre-NGX captures: a single selected frame or the first
    // 32 consecutive frames. The latter diagnoses whether nearly identical
    // CPU/GPU Pen inputs diverge during temporal reconstruction. Never
    // read back a pixel in the normal rendering path.
    const char* captureSingle = std::getenv("XYO_DLSS_RASTER_INPUT_CAPTURE");
    const char* captureSeries = std::getenv("XYO_DLSS_RASTER_INPUT_SERIES");
    if ((captureSingle && *captureSingle) ||
        (captureSeries && *captureSeries)) {
        ++dlssInputCaptureFrame_;
        int captureAt = 3;
        if (const char* raw = std::getenv("XYO_DLSS_RASTER_CAPTURE_FRAME")) {
            const int value = std::atoi(raw);
            if (value >= 1 && value <= 10000) captureAt = value;
        }
        const bool single = captureSingle && *captureSingle &&
            dlssInputCaptureFrame_ == uint64_t(captureAt);
        const bool series = captureSeries && *captureSeries &&
            dlssInputCaptureFrame_ <= 32;
        if (single || series) {
            std::vector<uint8_t> rgba(size_t(iw) * ih * 4);
            if (SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_RGBA32,
                                     rgba.data(), iw * 4) == 0) {
                const auto savePpm = [&](const char* filename) {
                    if (FILE* file = std::fopen(filename, "wb")) {
                        std::fprintf(file, "P6\n%d %d\n255\n", iw, ih);
                        for (size_t i = 0; i < rgba.size(); i += 4)
                            std::fwrite(rgba.data() + i, 1, 3, file);
                        std::fclose(file);
                    }
                };
                if (single) savePpm(captureSingle);
                if (series) {
                    const std::string filename =
                        std::string(captureSeries) + "-" +
                        std::to_string(dlssInputCaptureFrame_) + ".ppm";
                    savePpm(filename.c_str());
                }
            }
        }
    }
#endif
    stageRasterJitterX_ = stageRasterJitterY_ = 0;
    stageRect_ = saved;
    SDL_SetRenderTarget(renderer_, previous);
    if (embedded_) {
        SDL_Rect clip{saved.x, saved.y, saved.w, saved.h};
        SDL_RenderSetClipRect(renderer_, &clip);
    } else {
        SDL_RenderSetClipRect(renderer_, nullptr);
    }

    const int ow = std::max(1, static_cast<int>(std::lround(
        iw / renderScale_)));
    const int oh = std::max(1, static_cast<int>(std::lround(
        ih / renderScale_)));
    // 0.72 history weight is enough to remove frame-to-frame crawling without
    // visible trails; the shader clamps history to the local min/max so moving
    // sprites cannot smear.
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    // Experimental real NVIDIA NGX path, opt-in only.
    // Scratch has no depth/motion buffer; NGX temporal history is reset.
    if (realDlssEnabled_) {
        if (!glDlss_) glDlss_ = std::make_unique<render::DlssGlPipeline>();
        // Optical Flow cannot recover separate geometry at translucent
        // boundaries. Opt-in alpha-safe mode resets history only while a
        // partially translucent sprite intersects the stage viewport.
        static const bool safeAlphaTemporal = [] {
            const char* env = std::getenv("XYO_DLSS_ALPHA_SAFE");
            return env && env[0] == '1';
        }();
        static const bool biasAlphaTemporal = [] {
            const char* env = std::getenv("XYO_DLSS_ALPHA_BIAS");
            return env && env[0] == '1';
        }();
        bool forceHistoryReset = false;
        std::vector<render::DlssBiasRect> biasRects;
        if (safeAlphaTemporal || biasAlphaTemporal) {
            if (biasAlphaTemporal) biasRects.reserve(16);
            for (const auto& [id, drawable] : drawables_) {
                Target* target = drawable.target;
                if (!target || drawable.group != "sprite" ||
                    !target->visible) continue;
                const double ghost = target->effects.get("ghost");
                if (std::isfinite(ghost) && ghost >= 100.0) continue;
                const Skin* skin = skinForTarget(target);
                if (!skin) continue;
                const bool ghostPartial =
                    std::isfinite(ghost) && ghost > 0.0 && ghost < 100.0;
                if (!ghostPartial && !skin->hasIntrinsicTranslucency) continue;

                // AABB is in Scratch coordinates; convert to internal
                // low-resolution render pixels and clip to stage.
                double bounds[4]{};
                getDrawableBounds(drawable.id, bounds);
                const double halfW = stageW_ * 0.5;
                const double halfH = stageH_ * 0.5;
                if (bounds[1] <= -halfW || bounds[0] >= halfW ||
                    bounds[2] <= -halfH || bounds[3] >= halfH)
                    continue;
                if (safeAlphaTemporal) forceHistoryReset = true;
                if (biasAlphaTemporal) {
                    const double lx = stageX(bounds[0]) * iw / stageW_;
                    const double rx = stageX(bounds[1]) * iw / stageW_;
                    const double ty = stageY(bounds[2]) * ih / stageH_;
                    const double by = stageY(bounds[3]) * ih / stageH_;
                    if (!std::isfinite(lx) || !std::isfinite(rx) ||
                        !std::isfinite(ty) || !std::isfinite(by)) {
                        forceHistoryReset = true;
                        break;
                    }
                    const int x0 = std::clamp(int(std::floor(std::min(lx, rx))) - 2, 0, iw);
                    const int x1 = std::clamp(int(std::ceil(std::max(lx, rx))) + 2, 0, iw);
                    const int y0 = std::clamp(int(std::floor(std::min(ty, by))) - 2, 0, ih);
                    const int y1 = std::clamp(int(std::ceil(std::max(ty, by))) + 2, 0, ih);
                    if (x1 > x0 && y1 > y0) {
                        if (biasRects.size() == render::DlssVkBiasMask::kMaxRects) {
                            // Too many rectangles: fall back to the conservative
                            // whole-frame reset instead of silently dropping some.
                            forceHistoryReset = true;
                            biasRects.clear();
                            break;
                        }
                        biasRects.push_back({x0, y0, x1, y1});
                    }
                }
                if (safeAlphaTemporal && !biasAlphaTemporal) break;
            }
        }
        if (forceHistoryReset && std::getenv("XYO_DLSS_REAL_DEBUG")) {
            static bool loggedGhostReset = false;
            if (!loggedGhostReset) {
                loggedGhostReset = true;
                std::fprintf(stderr,
                    "[real DLSS] alpha-safe: visible partial opacity "
                    "(ghost effect or intrinsic costume alpha); "
                    "temporal history reset (XYO_DLSS_ALPHA_SAFE=1)\n");
            }
        }
        static const bool affineMotionEnabled = [] {
            const char* flag = std::getenv("XYO_DLSS_AFFINE_MOTION");
            return flag && flag[0] == '1';
        }();
        static const bool opaqueCoverageEnabled = [] {
            const char* flag = std::getenv("XYO_DLSS_OPAQUE_COVERAGE");
            return flag && flag[0] == '1';
        }() && affineMotionEnabled;
        static const bool rigidMotionEnabled = [] {
            const char* flag = std::getenv("XYO_DLSS_RIGID_MOTION");
            return flag && flag[0] == '1';
        }() || affineMotionEnabled;
        std::vector<render::DlssRigidMotionRect> rigidRects;
        if (rigidMotionEnabled) {
            std::vector<render::DlssRigidSprite> samples;
            samples.reserve(drawables_.size());
            for (const auto& [id, drawable] : drawables_) {
                Target* t = drawable.target;
                if (!t || drawable.group != "sprite" || !t->visible ||
                    t->effects.get("ghost") >= 100.0) continue;
                const Skin* skin = skinForTarget(t);
                if (!skin) continue;
                double b[4]{};
                getDrawableBounds(drawable.id, b);
                render::DlssRigidSprite sample{};
                sample.id = drawable.id;
                sample.costume = reinterpret_cast<uintptr_t>(skin);
                sample.centerX = float(stageX(t->x) * iw / stageW_);
                sample.centerY = float(stageY(t->y) * ih / stageH_);
                sample.left = float(stageX(std::min(b[0],b[1])) * iw / stageW_);
                sample.right = float(stageX(std::max(b[0],b[1])) * iw / stageW_);
                sample.top = float(stageY(std::max(b[2],b[3])) * ih / stageH_);
                sample.bottom = float(stageY(std::min(b[2],b[3])) * ih / stageH_);
                sample.size = float(t->size);
                sample.direction = float(t->direction);
                sample.rotationStyle = t->rotationStyle == "all around" ? 0 :
                    t->rotationStyle == "left-right" ? 1 : 2;
                const bool notFlipped =
                    sample.rotationStyle != 1 || t->direction >= 0;
                const bool unrotated = sample.rotationStyle != 0 ||
                    std::abs(t->direction - 90.0) < 0.000001;
                sample.opaqueUnrotated =
                    (skin->fullyOpaqueForRigidMotion ||
                     (opaqueCoverageEnabled && skin->dlssOpaqueCoverage)) &&
                    !t->effects.anyActive() && notFlipped &&
                    (affineMotionEnabled || unrotated);
                sample.opaqueBits = opaqueCoverageEnabled
                    ? skin->dlssOpaqueCoverage.get() : nullptr;

                // Reproduce the exact integer SDL_RenderCopyEx destination
                // and pivot used by drawDrawable(), not idealized Scratch
                // floating-point geometry. Needed for rotation and zoom.
                const double screenScale = double(iw) / stageW_;
                const double k = (t->size / 100.0) / skin->scale *
                                 screenScale;
                const double rasterW = skin->w * k;
                const double rasterH = skin->h * k;
                const double rasterX = stageX(t->x) * screenScale -
                        skin->rcx * skin->scale * k;
                const double rasterY = stageY(t->y) * screenScale -
                        skin->rcy * skin->scale * k;
                if (std::isfinite(rasterW) && std::isfinite(rasterH) &&
                    std::isfinite(rasterX) && std::isfinite(rasterY) &&
                    rasterW > 0 && rasterH > 0 &&
                    std::abs(rasterX) < 1.0e6 && std::abs(rasterY) < 1.0e6 &&
                    rasterW < 8192 && rasterH < 8192) {
                    sample.rasterX = float(std::lround(rasterX));
                    sample.rasterY = float(std::lround(rasterY));
                    sample.rasterW = float(std::lround(rasterW));
                    sample.rasterH = float(std::lround(rasterH));
                    const double px = skin->rcx * skin->scale * k;
                    const double py = skin->rcy * skin->scale * k;
                    if (std::isfinite(px) && std::isfinite(py) &&
                        std::abs(px) < 1.0e6 && std::abs(py) < 1.0e6) {
                        sample.pivotX = float(int(px));
                        sample.pivotY = float(int(py));
                    } else {
                        sample.opaqueUnrotated = false;
                    }
                } else {
                    sample.opaqueUnrotated = false;
                }
                sample.renderAngle = sample.rotationStyle == 0
                    ? float(t->direction - 90.0) : 0.0f;
                samples.push_back(sample);
            }
            rigidRects = rigidMotionTracker_.update(
                samples, iw, ih, affineMotionEnabled);
        }
        if (SDL_Texture* result = glDlss_->apply(renderer_, stageTarget_,
                                                 ow, oh, forceHistoryReset,
                                                 biasRects, rigidRects,
                                                 jitter.x, jitter.y,
                                                 jittered
                                                    ? previousJitter.x - jitter.x : 0,
                                                 jittered
                                                    ? previousJitter.y - jitter.y : 0)) {
            if (jittered) {
                previousDlssJitter_ = jitter;
                if (allowJitter) ++dlssJitterFrame_;
                if (allowJitter && std::getenv("XYO_DLSS_REAL_DEBUG") &&
                    dlssJitterFrame_ <= 3)
                    std::fprintf(stderr,
                        "[real DLSS] raster jitter frame %llu: "
                        "(%.4f, %.4f) input pixels\n",
                        static_cast<unsigned long long>(dlssJitterFrame_),
                        jitter.x, jitter.y);
            }
            const SDL_Rect dst = sdlRect(saved);
            SDL_RenderCopy(renderer_, result, nullptr, &dst);
            return;
        }
        // Never reuse stale sprite state after a failed NGX frame.
        rigidMotionTracker_.reset();
        if (jittered) {
            // NGX rejection must not leave a jittered sprite/pen image in
            // the conventional GL upscaler fallback.
            dlssJitterFrame_ = 0;
            previousDlssJitter_ = {};
            dlssJitterMotionGate_.reset();
            SDL_Texture* oldTarget = SDL_GetRenderTarget(renderer_);
            if (SDL_SetRenderTarget(renderer_, stageTarget_) == 0) {
                stageRect_ = IRect{0, 0, iw, ih};
                drawStageContent();
                stageRect_ = saved;
                SDL_SetRenderTarget(renderer_, oldTarget);
            }
        }
    }
#endif
    const float history = renderTemporal_ ? 0.72f : 0.0f;
    SDL_Texture* upscaled = glUpscale_->apply(
        renderer_, stageTarget_, ow, oh,
        static_cast<float>(renderSharpness_), history);
    const SDL_Rect dst = sdlRect(saved);
    if (upscaled) {
        SDL_RenderCopy(renderer_, upscaled, nullptr, &dst);
    } else {
        // Unexpected GL failure: still show the frame (nearest/linear stretch).
        SDL_SetTextureScaleMode(stageTarget_, SDL_ScaleModeLinear);
        SDL_RenderCopy(renderer_, stageTarget_, nullptr, &dst);
    }
}

void SdlRenderer::drawStageArea() {
    SDL_Rect r = sdlRect(stageRect_);
    SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
    SDL_RenderFillRect(renderer_, &r);
}

void SdlRenderer::drawDrawable(Drawable& d) {
    Target* t = d.target;
    SpriteProfileRow* perSprite = nullptr;
    if (profileActive_ && t && t->sprite && d.group == "sprite") {
        auto [it, inserted] = spriteProfileTotals_.try_emplace(t->sprite);
        perSprite = &it->second;
        if (inserted) perSprite->name = SStr::toUtf8(t->sprite->name);
    }
    RenderProfileTimer timing(profileActive_, d.group == "sprite"
        ? frameProfile_.spriteMs : frameProfile_.backdropMs,
        perSprite ? &perSprite->drawMs : nullptr);
    if (!t) return;
    if (d.group == "sprite" && !t->visible) return;
    // ghost >= 100 produces zero alpha for every source texel, regardless
    // of the other six graphic effects. Nothing can contribute to the
    // displayed framebuffer. Skip costly software effect image generation
    // and texture uploads here; collision and pen stamping use independent
    // renderer paths and still inspect the unmodified target effects.
    static const bool cullTransparentGhost = [] {
        const char* flag = std::getenv("XYO_RENDER_GHOST100_CULL");
        return !flag || flag[0] != '0';
    }();
    if (cullTransparentGhost && t->effects.get("ghost") >= 100.0)
        return;
    Skin* s = skinForTarget(t);
    if (!s || !s->tex) return;
    DrawXform f;
    if (!xformFor(d, *s, f)) return;
    // A changing ghost value is a texture-wide alpha modulation, not an
    // image-processing operation. Keep the base texture resident on the GPU
    // instead of generating/uploading a new full-size effect texture for each
    // animation frame. Collision, colour sampling and stamping still use
    // renderedFor() and its CPU pixels when they need an exact image.
    const double ghost = t->effects.get("ghost");
    const bool modulateGhost = std::isfinite(ghost) && ghost != 0.0;
    // The colour/spatial variant is independent of ghost. Reuse it while
    // opacity animates, instead of caching one large image per ghost value.
    GraphicEffects withoutGhost;
    if (modulateGhost) {
        withoutGhost = t->effects;
        withoutGhost["ghost"] = 0.0;
    }
    const GraphicEffects& visualFx =
        modulateGhost ? withoutGhost : t->effects;
    SDL_Texture* texture = nullptr;
    if (hasActiveEffects(visualFx)) {
        if (!gpuEffects_) gpuEffects_ = std::make_unique<GlEffects>();
        if (gpuEffects_->available(renderer_)) {
            if (d.gpuEffectTexture &&
                (d.gpuEffectWidth != s->w || d.gpuEffectHeight != s->h))
                releaseGpuEffectTexture(d);
            if (!d.gpuEffectTexture) {
                const size_t bytes = size_t(s->w) * s->h * 4;
                budgetGpuEffectTexture(d, bytes);
                d.gpuEffectTexture = SDL_CreateTexture(
                    renderer_, SDL_PIXELFORMAT_RGBA32,
                    SDL_TEXTUREACCESS_TARGET, s->w, s->h);
                if (d.gpuEffectTexture) {
                    d.gpuEffectWidth = s->w;
                    d.gpuEffectHeight = s->h;
                    d.gpuEffectBytes = bytes;
                    gpuEffectCacheBytes_ += bytes;
                    SDL_SetTextureBlendMode(d.gpuEffectTexture,
                                            SDL_BLENDMODE_BLEND);
                }
            }
            if (d.gpuEffectTexture) {
                std::string key = effectKey(visualFx);
                if (d.gpuEffectSource != s->tex || d.gpuEffectKey != key) {
                    RenderProfileTimer timer(profileActive_,
                                             frameProfile_.gpuEffectMs);
                    if (gpuEffects_->apply(renderer_, s->tex,
                                           d.gpuEffectTexture,
                                           s->w, s->h, visualFx)) {
                        d.gpuEffectSource = s->tex;
                        d.gpuEffectKey = key;
                        if (profileActive_) ++frameProfile_.gpuEffectPasses;
                    } else {
                        d.gpuEffectSource = nullptr;
                        d.gpuEffectKey.clear();
                    }
                }
                if (d.gpuEffectSource == s->tex &&
                    d.gpuEffectKey == key) {
                    texture = d.gpuEffectTexture;
                    d.gpuEffectLastUsed = ++gpuEffectClock_;
                }
            }
        }
    }
    // Software, OpenGL ES and unsupported GL drivers use the original CPU
    // path. Collision queries never use the GPU cache.
    Rendered r;
    const Rendered* rd = nullptr;
    if (!texture) {
        rd = renderedFor(t, s, &r,
                         modulateGhost ? &withoutGhost : nullptr);
        texture = rd ? rd->tex : nullptr;
    }
    if (!texture) return;

    double scr = stageRect_.w / double(stageW_);      // window px / 論理 px
    double k = (t->size / 100.0) / s->scale * scr;    // tex px → window px
    double winCx = stageRect_.x + f.cx * scr;
    double winCy = stageRect_.y + f.cy * scr;
    SDL_Rect dst{
        static_cast<int>(std::lround(winCx - s->rcx * s->scale * k)),
        static_cast<int>(std::lround(winCy - s->rcy * s->scale * k)),
        static_cast<int>(std::lround(s->w * k)),
        static_cast<int>(std::lround(s->h * k)),
    };
    if (dst.w <= 0 || dst.h <= 0) return;

    double angle = 0;
    SDL_RendererFlip flip = SDL_FLIP_NONE;
    if (!t->isStage && t->rotationStyle == "all around")
        angle = t->direction - 90.0;
    else if (!t->isStage && t->rotationStyle == "left-right" &&
             t->direction < 0)
        flip = SDL_FLIP_HORIZONTAL;
    SDL_Point center{static_cast<int>(s->rcx * s->scale * k),
                     static_cast<int>(s->rcy * s->scale * k)};
    uint8_t originalAlpha = 255;
    if (modulateGhost) {
        SDL_GetTextureAlphaMod(texture, &originalAlpha);
        const auto opacity = static_cast<uint8_t>(std::lround(
            (1.0 - std::clamp(ghost, 0.0, 100.0) / 100.0) * 255.0));
        SDL_SetTextureAlphaMod(texture, opacity);
    }
    if (stageRasterJitterX_ != 0 || stageRasterJitterY_ != 0) {
        const SDL_FRect shifted{float(dst.x) + stageRasterJitterX_,
                                float(dst.y) + stageRasterJitterY_,
                                float(dst.w), float(dst.h)};
        const SDL_FPoint pivot{float(center.x), float(center.y)};
        SDL_RenderCopyExF(renderer_, texture, nullptr, &shifted, angle,
                          &pivot, flip);
    } else {
        SDL_RenderCopyEx(renderer_, texture, nullptr, &dst, angle, &center,
                         flip);
    }
    if (modulateGhost) SDL_SetTextureAlphaMod(texture, originalAlpha);
    if (profileActive_) {
        if (d.group == "sprite") ++frameProfile_.sprites;
        else ++frameProfile_.backdrops;
        if (perSprite) ++perSprite->copies;
    }
}

std::vector<SpriteProfileRow> SdlRenderer::profileSprites() const {
    std::vector<SpriteProfileRow> result;
    result.reserve(spriteProfileTotals_.size());
    for (const auto& [sprite, row] : spriteProfileTotals_) {
        (void)sprite;
        result.push_back(row);
    }
    std::sort(result.begin(), result.end(),
              [](const SpriteProfileRow& a, const SpriteProfileRow& b) {
                  return a.drawMs > b.drawMs;
              });
    return result;
}

void SdlRenderer::drawPenLayer() {
    RenderProfileTimer timing(profileActive_, frameProfile_.penMs);
    if (!penTex_) return;
    penFlushCpuBatch();   // 遅延バッチを penPx_ へ反映
    // gpuDirect: ペン FBO が SDL テクスチャそのもの（interop）。readback も
    // premult→straight 変換も SDL_UpdateTexture も不要。
    bool gpuDirect = false;
#if defined(XYO_PEN_GL)
    gpuDirect = penUploadGpu();
    if (!gpuDirect) penSyncCpu();
#else
    penSyncCpu();   // GPU バッチが残っていれば FBO へ描画し penPx_ へ戻す
#endif
    // Capture the content change before CPU upload clears penDirty_.
    // With zero-copy GL interop, penDirty_ can remain true indefinitely:
    // sdlTexDirty is the actual change flag for that path.
    bool penVisualChanged = penDirty_;
#if defined(XYO_PEN_GL)
    if (gpuDirect) penVisualChanged = glPen_ && glPen_->sdlTexDirty;
#endif
    if (penDirty_ && !gpuDirect) {
        {
            PenTimer pconv(&g_penProf.convertMs, true);
            g_penProf.convPx += penPx_.size() / 4;
            for (size_t i = 0; i < penPx_.size(); i += 4) {
                uint8_t a = penPx_[i + 3];
                uint8_t* q = &penUploadPx_[i];
                if (a == 255) { std::memcpy(q, &penPx_[i], 4); continue; }
                if (a == 0) { std::memset(q, 0, 4); continue; }
                for (int c = 0; c < 3; ++c)
                    q[c] = static_cast<uint8_t>(
                        std::min(255, (penPx_[i + c] * 255 + a / 2) / a));
                q[3] = a;
            }
        }
        {
            PenTimer pup(&g_penProf.uploadMs, true);
            ++g_penProf.uploads;
            SDL_UpdateTexture(penTex_, nullptr, penUploadPx_.data(),
                              penW_ * 4);
        }
        penDirty_ = false;
    }
    // Pen-only FidelityFX FSR 1 (EASU + RCAS). Keep the persistent pen FBO
    // at native resolution; only its display copy is reconstructed.
    SDL_Texture* displayPen = penTex_;
    bool replayingPenPrimitives = false;
    bool replayingPenOnGpu = false;
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2)
    // Optional display-only analytic rerasterization. The *persistent* pen
    // FBO/CPU bytes remain unchanged for collision, stamps and snapshots.
    // Only a complete, bounded stroke history since the last penClear is
    // eligible; any stamp or restore disables it until the next clear.
    static const bool replayPenEnabled = [] {
        const char* flag = std::getenv("XYO_DLSS_PEN_PRIMITIVE_REPLAY");
        return flag && flag[0]=='1';
    }();
    if (replayPenEnabled && realDlssEnabled_ && dlssPenReplayValid_ &&
        !penFsrEnabled_ &&
        (stageRasterJitterX_ != 0 || stageRasterJitterY_ != 0) &&
        stageRect_.w > 0 && stageRect_.h > 0 &&
        !dlssPenReplayStrokes_.empty()) {
        const int w=stageRect_.w, h=stageRect_.h;
        static const bool gpuPrimitiveReplay = [] {
            const char* flag = std::getenv("XYO_DLSS_PEN_REPLAY_GPU");
            return flag && flag[0]=='1';
        }();
#if defined(XYO_PEN_GL)
        if (gpuPrimitiveReplay &&
            penReplayOnGpu(w,h,stageRasterJitterX_,stageRasterJitterY_)) {
            displayPen = dlssPenReplayGpuTex_;
            replayingPenPrimitives = true;
            replayingPenOnGpu = true;
            if (std::getenv("XYO_DLSS_REAL_DEBUG")) {
                static bool loggedGpuPenReplay = false;
                if (!loggedGpuPenReplay) {
                    loggedGpuPenReplay = true;
                    std::fprintf(stderr,
                        "[real DLSS] GPU pen primitive rerasterization active: "
                        "%zu strokes at %dx%d with (%.4f, %.4f) jitter\n",
                        dlssPenReplayStrokes_.size(),w,h,
                        stageRasterJitterX_,stageRasterJitterY_);
                }
            }
        }
#endif
        // Devices without compatible shared OpenGL FBO/instancing retain the
        // existing CPU replay, not the persistent Pen texture.
        if (!replayingPenPrimitives &&
            render::dlssReplayPenStrokes(
                dlssPenReplayStrokes_, stageW_, stageH_,w,h,
                stageRasterJitterX_, stageRasterJitterY_,
                dlssPenReplayPixels_)) {
        if (dlssPenReplayTex_ &&
            (w!=dlssPenReplayW_ || h!=dlssPenReplayH_)) {
            SDL_DestroyTexture(dlssPenReplayTex_);
            dlssPenReplayTex_ = nullptr;
        }
        if (!dlssPenReplayTex_) {
            dlssPenReplayTex_=SDL_CreateTexture(
                renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                w, h);
            if (dlssPenReplayTex_) {
                dlssPenReplayW_=w; dlssPenReplayH_=h;
                SDL_SetTextureBlendMode(dlssPenReplayTex_, SDL_BLENDMODE_BLEND);
            }
        }
        if (dlssPenReplayTex_ &&
            SDL_UpdateTexture(dlssPenReplayTex_, nullptr,
                              dlssPenReplayPixels_.data(), w*4)==0) {
            displayPen=dlssPenReplayTex_;
            replayingPenPrimitives=true;
            if (std::getenv("XYO_DLSS_REAL_DEBUG")) {
                static bool loggedPenReplay=false;
                if (!loggedPenReplay) {
                    loggedPenReplay=true;
                    std::fprintf(stderr,
                        "[real DLSS] pen primitive rerasterization active: "
                        "%zu strokes at %dx%d with (%.4f, %.4f) jitter\n",
                        dlssPenReplayStrokes_.size(),w,h,
                        stageRasterJitterX_,stageRasterJitterY_);
                }
            }
        }
        }
    }
#endif
    if (!replayingPenPrimitives && penFsrEnabled_ &&
        stageRect_.w > 0 && stageRect_.h > 0) {
        double outputScale = 1.0;
        if (!embedded_ && window_) {
            int rw = 0, rh = 0, ww = 0, wh = 0;
            SDL_GetRendererOutputSize(renderer_, &rw, &rh);
            SDL_GetWindowSize(window_, &ww, &wh);
            if (rw > 0 && rh > 0 && ww > 0 && wh > 0)
                outputScale = std::min(double(rw) / ww, double(rh) / wh);
        }
        const int outputW = std::max(1, int(std::lround(stageRect_.w * outputScale)));
        const int outputH = std::max(1, int(std::lround(stageRect_.h * outputScale)));
        if (outputW > penW_ && outputH > penH_) {
            if (!glPenFsr_) glPenFsr_ = std::make_unique<GlFsrPen>();
            if (glPenFsr_->available(renderer_)) {
                if (SDL_Texture* result = glPenFsr_->apply(
                        renderer_, penTex_, outputW, outputH,
                        gpuDirect, 0.65f, penVisualChanged, penFsrRcas_)) {
                    displayPen = result;
#if defined(XYO_PEN_GL)
                    if (glPen_) glPen_->sdlTexDirty = false;
#endif
                }
            }
        }
    }
    SDL_Rect r = sdlRect(stageRect_);
    // Fractional pen display sampling needs linear filtering; otherwise a
    // half-pixel shift remains quantized to nearest-neighbor texels. Apply
    // only during the opt-in jitter copy and restore the original sampler.
    static const bool jitterPenFilter = [] {
        const char* flag = std::getenv("XYO_DLSS_JITTER_PEN_FILTER");
        return flag && flag[0] == '1';
    }();
    SDL_ScaleMode originalPenScaleMode = SDL_ScaleModeNearest;
    const bool restorePenScaleMode =
        !replayingPenPrimitives && jitterPenFilter &&
        (stageRasterJitterX_ != 0 || stageRasterJitterY_ != 0) &&
        SDL_GetTextureScaleMode(displayPen, &originalPenScaleMode) == 0 &&
        originalPenScaleMode != SDL_ScaleModeLinear &&
        SDL_SetTextureScaleMode(displayPen, SDL_ScaleModeLinear) == 0;
    if (jitterPenFilter && std::getenv("XYO_DLSS_REAL_DEBUG")) {
        static bool loggedPenSampler = false;
        if (!loggedPenSampler &&
            (stageRasterJitterX_ != 0 || stageRasterJitterY_ != 0)) {
            loggedPenSampler = true;
            std::fprintf(stderr,
                "[real DLSS] pen subpixel sampler: previous=%d, "
                "linear interpolation %s\n",
                int(originalPenScaleMode),
                restorePenScaleMode ? "active" : "already active/unavailable");
        }
    }
    {
        PenTimer pcopy(&g_penProf.copyMs, true);
        // interop ではペン FBO がそのまま SDL テクスチャになる。GL の
        // テクスチャ行 0 は画面下端なので、SDL 側で上下反転して描く
        // （非 interop 経路は readback 時に CPU 側で反転済み）。
        if (replayingPenPrimitives) {
            // Both replay paths already rasterized at the jittered location.
            // GPU FBO RGBA is bottom-up, CPU RGBA is top-down.
            if (replayingPenOnGpu)
                SDL_RenderCopyEx(renderer_, displayPen, nullptr, &r,
                                 0.0, nullptr, SDL_FLIP_VERTICAL);
            else
                SDL_RenderCopy(renderer_, displayPen, nullptr, &r);
        } else if (stageRasterJitterX_ != 0 || stageRasterJitterY_ != 0) {
            const SDL_FRect shifted{float(r.x) + stageRasterJitterX_,
                                    float(r.y) + stageRasterJitterY_,
                                    float(r.w), float(r.h)};
            if (gpuDirect)
                SDL_RenderCopyExF(renderer_, displayPen, nullptr, &shifted,
                                  0.0, nullptr, SDL_FLIP_VERTICAL);
            else
                SDL_RenderCopyF(renderer_, displayPen, nullptr, &shifted);
        } else if (gpuDirect) {
            SDL_RenderCopyEx(renderer_, displayPen, nullptr, &r, 0.0, nullptr,
                             SDL_FLIP_VERTICAL);
        } else {
            SDL_RenderCopy(renderer_, displayPen, nullptr, &r);
        }
    }
    if (restorePenScaleMode)
        SDL_SetTextureScaleMode(displayPen, originalPenScaleMode);
}

SDL_Texture* SdlRenderer::textTexture(const std::u16string& s, int px,
                                      uint8_t r, uint8_t g, uint8_t b,
                                      int* w, int* h, bool bold) {
    std::string key = SStr::toUtf8(s);
    char suffix[40];
    std::snprintf(suffix, sizeof(suffix), "|%d|%02x%02x%02x|%d", px, r, g, b,
                  bold ? 1 : 0);
    key += suffix;
    auto it = textCache_.find(key);
    if (it != textCache_.end()) {
        *w = it->second.w;
        *h = it->second.h;
        return it->second.tex;
    }
    FontRenderer* fr = FontRenderer::get();
    std::vector<uint8_t> bmp;
    int tw = 0, th = 0;
    if (!fr->render(s, px, r, g, b, bmp, tw, th, bold)) return nullptr;
    SDL_Surface* surf =
        SDL_CreateRGBSurfaceWithFormatFrom(bmp.data(), tw, th, 32, tw * 4,
                                           SDL_PIXELFORMAT_RGBA32);
    if (!surf) return nullptr;
    SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer_, surf);
    SDL_FreeSurface(surf);
    if (!tex) return nullptr;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    textCache_[key] = {tex, tw, th};
    *w = tw;
    *h = th;
    return tex;
}

void SdlRenderer::drawBubble(Target* t) {
    RenderProfileTimer timing(profileActive_, frameProfile_.uiMs);
    FontRenderer* fr = FontRenderer::get();
    if (!fr->ok()) return;
    double scr = stageRect_.w / double(stageW_);
    int px = std::max(10, static_cast<int>(12 * scr));
    int tw = 0, th = 0;
    SDL_Texture* tex = textTexture(t->bubbleText, px, 0x2e, 0x2e, 0x2e, &tw, &th);
    if (!tex) return;
    // バブルはスプライト bounds の上に配置
    double b[4];
    int id = drawableOfTarget(t);
    getDrawableBounds(id, b);
    double anchorX = stageX(
        std::max(b[0], std::min(b[1], stageW_ / 2.0 - 60)));
    double anchorY = stageY(std::max(b[2], b[3]));
    int padX = static_cast<int>(8 * scr), padY = static_cast<int>(6 * scr);
    int bw = tw + 2 * padX, bh = th + 2 * padY;
    int bx = static_cast<int>(stageRect_.x + anchorX * scr);
    int by = static_cast<int>(stageRect_.y + (anchorY - bh / scr - 8) * scr);
    if (bx + bw > stageRect_.x + stageRect_.w)
        bx = stageRect_.x + stageRect_.w - bw;
    if (bx < stageRect_.x) bx = stageRect_.x;
    if (by < stageRect_.y) by = stageRect_.y;
    // 本体（角丸）+ しっぽ
    SDL_Rect box{bx, by, bw, bh};
    roundedBox(renderer_, box, static_cast<int>(8 * scr),
               255, 255, 255, 255, 0x94, 0xa0, 0xae, 255);
    if (t->bubbleType == "say") {
        SDL_Point tail[3] = {
            {bx + bw / 5, by + bh},
            {bx + bw / 5 + static_cast<int>(12 * scr), by + bh},
            {bx + bw / 8, by + bh + static_cast<int>(10 * scr)},
        };
        SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
        for (int dy = 0; dy < static_cast<int>(8 * scr); ++dy)
            SDL_RenderDrawLine(renderer_, tail[0].x + dy / 2, tail[0].y + dy,
                               tail[1].x - dy / 2, tail[1].y + dy);
    } else {   // think — 円2つ
        int r1 = static_cast<int>(3 * scr), r2 = static_cast<int>(5 * scr);
        SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
        SDL_Rect c1{bx + bw / 4 - r1, by + bh + static_cast<int>(4 * scr),
                    2 * r1, 2 * r1};
        SDL_Rect c2{bx + bw / 4 - r2 + static_cast<int>(8 * scr),
                    by + bh - r2 / 2, 2 * r2, 2 * r2};
        SDL_RenderFillRect(renderer_, &c2);
        SDL_RenderFillRect(renderer_, &c1);
        SDL_SetRenderDrawColor(renderer_, 0x94, 0xa0, 0xae, 255);
        SDL_RenderDrawRect(renderer_, &c1);
    }
    SDL_Rect dt{bx + padX, by + padY, tw, th};
    SDL_RenderCopy(renderer_, tex, nullptr, &dt);
}

namespace {

/// scratch-gui opcode-labels.js のラベル表（モニタ表示用）。
/// data_variable / data_listcontents は params から名前を取る。
std::u16string lowerU16(std::u16string v) {
    for (char16_t& c : v)
        if (c >= u'A' && c <= u'Z') c = char16_t(c - u'A' + u'a');
    return v;
}

std::u16string monitorOpcodeLabel(
    const std::string& opcode,
    const std::map<std::string, std::u16string>& params) {
    auto param = [&](const char* k) -> std::u16string {
        auto it = params.find(k);
        return it == params.end() ? std::u16string() : it->second;
    };
    if (opcode == "data_variable") return param("VARIABLE");
    if (opcode == "data_listcontents") return param("LIST");
    if (opcode == "motion_direction") return u"direction";
    if (opcode == "motion_xposition") return u"x position";
    if (opcode == "motion_yposition") return u"y position";
    if (opcode == "looks_size") return u"size";
    if (opcode == "looks_costumenumbername")
        return lowerU16(param("NUMBER_NAME")) == u"number" ? u"costume number"
                                                           : u"costume name";
    if (opcode == "looks_backdropnumbername")
        return lowerU16(param("NUMBER_NAME")) == u"number"
                   ? u"backdrop number"
                   : u"backdrop name";
    if (opcode == "looks_backdropname") return u"backdrop name";
    if (opcode == "sound_volume") return u"volume";
    if (opcode == "sound_tempo") return u"tempo";
    if (opcode == "sensing_answer") return u"answer";
    if (opcode == "sensing_loudness") return u"loudness";
    if (opcode == "sensing_online") return u"online";
    if (opcode == "sensing_username") return u"username";
    if (opcode == "sensing_timer") return u"timer";
    if (opcode == "sensing_current") {
        const std::u16string m = lowerU16(param("CURRENTMENU"));
        if (m == u"year") return u"year";
        if (m == u"month") return u"month";
        if (m == u"date") return u"date";
        if (m == u"dayofweek") return u"day of week";
        if (m == u"hour") return u"hour";
        if (m == u"minute") return u"minute";
        if (m == u"second") return u"second";
        return u"";
    }
    // 未知 opcode は最初の param（従来動作）
    for (auto& [k, v] : params) {
        (void)k;
        return v;
    }
    return std::u16string();
}

/// モニタの値チップ色（scratch-gui color-mode default）: カテゴリ色。
void monitorChipColor(const std::string& opcode, uint8_t out[3]) {
    if (opcode.rfind("data_listcontents", 0) == 0 || opcode == "data_listcontents") {
        out[0] = 0xFF; out[1] = 0x66; out[2] = 0x1A; return;   // data_lists
    }
    if (opcode.rfind("motion_", 0) == 0) { out[0]=0x4C; out[1]=0x97; out[2]=0xFF; return; }
    if (opcode.rfind("looks_", 0) == 0) { out[0]=0x99; out[1]=0x66; out[2]=0xFF; return; }
    if (opcode.rfind("sound_", 0) == 0) { out[0]=0xCF; out[1]=0x63; out[2]=0xCF; return; }
    if (opcode.rfind("sensing_", 0) == 0) { out[0]=0x5C; out[1]=0xB1; out[2]=0xD6; return; }
    if (opcode.rfind("operator_", 0) == 0) { out[0]=0x59; out[1]=0xC0; out[2]=0x59; return; }
    if (opcode.rfind("pen_", 0) == 0) { out[0]=0x0F; out[1]=0xBD; out[2]=0x8C; return; }
    out[0] = 0xFF; out[1] = 0x8C; out[2] = 0x1A;   // data（変数）
}

// scratch-gui（monitor.css / monitor.jsx / color-mode default）の色。
constexpr uint8_t kMonBg[3] = {0xE5, 0xF0, 0xFF};            // $ui-primary
constexpr uint8_t kMonText[3] = {0x57, 0x5E, 0x75};          // $text-primary
constexpr uint8_t kMonVar[3] = {0xFF, 0x8C, 0x1A};           // data
constexpr uint8_t kMonList[3] = {0xFF, 0x66, 0x1A};          // data_lists
constexpr uint8_t kMonBorder[4] = {0, 0, 0, 38};             // rgba(0,0,0,.15)

/// scratch-gui monitor-adapter.js 相当: 数値は toFixed(6) → Number →
/// 文字列（リスト項目は丸めない — GUI 側は item.toString() のみ）。
std::u16string monitorText(Value v, bool round6) {
    if (round6 && v.isNumber()) {
        const double d = v.asNumberUnchecked();
        if (!std::isfinite(d) || std::fabs(d) >= 1e21)
            return jsnum::toString16(d);   // JS toFixed の指数フォールバック
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6f", d);
        v = Value::numCanonical(std::strtod(buf, nullptr));
    }
    SStr* s = cast::toString(v);
    return s ? std::u16string(s->view()) : std::u16string();
}

} // namespace

/// 変数・リストモニタ。scratch-gui の monitor.css / monitor.jsx
/// （light color mode）に合わせる:
///   default : [太字ラベル #575E75] [値チップ #FF8C1A + 白文字]
///   large   : カテゴリ色の箱 + 白 16px の値だけ
///   slider  : default + range 入力
///   list    : 白ヘッダ（下線・中央太字）/ 本体 #E5F0FF / 行 24px
///             （太字 index + 値チップ #FF661A + 白文字 + 1px 枠）/ 白フッタ
/// コンテナは #E5F0FF + 1px rgba(0,0,0,.15) + radius 4（$space/2）。
void SdlRenderer::drawMonitors() {
    RenderProfileTimer timing(profileActive_, frameProfile_.monitorMs);
    FontRenderer* fr = FontRenderer::get();
    if (!fr->ok()) return;

    const double scr = stageRect_.w / double(stageW_);
    auto S = [&](double v) {
        return static_cast<int>(std::lround(v * scr));
    };
    const int fontPx = std::max(8, S(12));     // 0.75rem
    const int largePx = std::max(9, S(16));    // 1rem
    const int rad = std::max(1, S(4));         // $space / 2
    const int pad = std::max(1, S(3));         // container / header padding
    const int mar = std::max(1, S(5));         // label / value の margin
    const int rowH = std::max(8, S(24));       // .list-row 高さ
    const int chipH = std::max(6, S(22));      // .list-value 高さ
    const int innerPad = std::max(1, S(3));    // .value-inner padding
    const int lineH = std::max(8, fr->lineHeight(fontPx));

    sliderRects_.clear();
    sliderTravel_.clear();

    // FontRenderer に太字が無いので 1px 重ねで近似する。
    auto blit = [&](SDL_Texture* t, int x, int y, int w, int h) {
        if (!t) return;
        SDL_Rect d{x, y, w, h};
        SDL_RenderCopy(renderer_, t, nullptr, &d);
    };
    // 上端 / 下端だけ角丸に塗る（リストのヘッダ・フッタ）
    auto fillTopRounded = [&](const SDL_Rect& r, int radius, uint8_t cr,
                              uint8_t cg, uint8_t cb) {
        fillRoundedRect(renderer_, r, radius, cr, cg, cb, 255);
        SDL_SetRenderDrawColor(renderer_, cr, cg, cb, 255);
        SDL_Rect lower{r.x, r.y + radius, r.w, r.h - radius};
        SDL_RenderFillRect(renderer_, &lower);
    };
    auto fillBottomRounded = [&](const SDL_Rect& r, int radius, uint8_t cr,
                                 uint8_t cg, uint8_t cb) {
        fillRoundedRect(renderer_, r, radius, cr, cg, cb, 255);
        SDL_SetRenderDrawColor(renderer_, cr, cg, cb, 255);
        SDL_Rect upper{r.x, r.y, r.w, r.h - radius};
        SDL_RenderFillRect(renderer_, &upper);
    };

    for (auto& [id, rec] : rt_->monitorState.records) {
        if (!rec.visible || rec.id.empty()) continue;

        // ラベル = "Sprite1: name" or "name"（opcode 依存 — opcode-labels 準拠）
        const std::u16string name = monitorOpcodeLabel(rec.opcode, rec.params);
        const std::u16string label =
            rec.spriteName.empty() ? name : rec.spriteName + u": " + name;
        uint8_t chip[3];
        monitorChipColor(rec.opcode, chip);
        const int mx0 = stageRect_.x + static_cast<int>(rec.x * scr);
        const int my0 = stageRect_.y + static_cast<int>(rec.y * scr);

        if (rec.mode == "list") {
            // ---- リストモニタ ----
            std::u16string listName;
            if (auto it = rec.params.find("LIST"); it != rec.params.end())
                listName = it->second;
            SList* list = nullptr;
            for (Target* t : rt_->targets) {
                if (!t->sprite) continue;
                if (!rec.targetId.empty() && t->id != rec.targetId &&
                    !(rec.spriteName.empty() && t->isStage))
                    continue;
                if (Variable* var =
                        t->lookupVariableByNameAndType(listName, "list")) {
                    list = var->list;
                    break;
                }
            }
            const uint32_t rows = list ? list->len : 0;
            const int w = S(rec.width > 0 ? rec.width : 110);
            const int h = S(rec.height > 0 ? rec.height : 200);
            const int mx =
                std::clamp(mx0, stageRect_.x,
                           std::max(stageRect_.x,
                                    stageRect_.x + stageRect_.w - w));
            const int my =
                std::clamp(my0, stageRect_.y,
                           std::max(stageRect_.y,
                                    stageRect_.y + stageRect_.h - h));
            SDL_Rect box{mx, my, w, h};
            roundedBox(renderer_, box, rad, kMonBg[0], kMonBg[1], kMonBg[2],
                       255, kMonBorder[0], kMonBorder[1], kMonBorder[2],
                       kMonBorder[3]);

            // ヘッダ（白・下線・中央太字）
            int hw = 0, hh = 0;
            SDL_Texture* ht =
                textTexture(label, fontPx, kMonText[0], kMonText[1],
                            kMonText[2], &hw, &hh, true);
            const int band = std::max(hh + 2 * pad, S(22));
            SDL_Rect hdr{mx + 1, my + 1, w - 2, band};
            fillTopRounded(hdr, std::max(1, rad - 1), 0xFF, 0xFF, 0xFF);
            SDL_SetRenderDrawColor(renderer_, kMonBorder[0], kMonBorder[1],
                                   kMonBorder[2], kMonBorder[3]);
            SDL_RenderDrawLine(renderer_, hdr.x, hdr.y + band - 1,
                               hdr.x + hdr.w - 1, hdr.y + band - 1);
            blit(ht, mx + (w - hw) / 2, my + 1 + (band - hh) / 2, hw, hh);

            // フッタ（白）: 左 "+" / 中央 "length N" / 右 "="
            SDL_Rect ftr{mx + 1, my + h - 1 - band, w - 2, band};
            fillBottomRounded(ftr, std::max(1, rad - 1), 0xFF, 0xFF, 0xFF);
            char lenBuf[32];
            std::snprintf(lenBuf, sizeof(lenBuf), "length %u", rows);
            std::u16string lenText;
            for (const char* p = lenBuf; *p; ++p)
                lenText.push_back(static_cast<char16_t>(*p));
            int lw = 0, lh = 0;
            SDL_Texture* ltx =
                textTexture(lenText, fontPx, kMonText[0], kMonText[1],
                            kMonText[2], &lw, &lh, true);
            blit(ltx, mx + (w - lw) / 2, ftr.y + (band - lh) / 2, lw, lh);
            int pw = 0, ph = 0;
            SDL_Texture* plus = textTexture(u"+", fontPx, kMonText[0],
                                            kMonText[1], kMonText[2], &pw,
                                            &ph, true);
            blit(plus, mx + pad + 1, ftr.y + (band - ph) / 2, pw, ph);
            int ew = 0, eh = 0;
            SDL_Texture* eq = textTexture(u"=", fontPx, kMonText[0],
                                          kMonText[1], kMonText[2], &ew, &eh,
                                          true);
            blit(eq, mx + w - pad - 1 - ew, ftr.y + (band - eh) / 2, ew, eh);

            // 本体: 行 24px、はみ出す分はクリップ + スクロールバー
            SDL_Rect body{mx + 1, my + 1 + band, w - 2, h - 2 - 2 * band};
            SDL_RenderSetClipRect(renderer_, &body);
            if (rows == 0) {
                int ew2 = 0, eh2 = 0;
                SDL_Texture* et =
                    textTexture(u"(empty)", fontPx, kMonText[0], kMonText[1],
                                kMonText[2], &ew2, &eh2);
                blit(et, mx + (w - ew2) / 2, body.y + pad, ew2, eh2);
            }
            const int visible = std::max(1, body.h / rowH);
            const bool scroll = int(rows) > visible;
            const int sbW = scroll ? std::max(2, S(8)) : 0;
            for (int i = 0; i < visible && i < int(rows); ++i) {
                const int ry = body.y + i * rowH;
                char tmp[16];
                std::snprintf(tmp, sizeof(tmp), "%d", i + 1);
                std::u16string idx;
                for (const char* p = tmp; *p; ++p)
                    idx.push_back(static_cast<char16_t>(*p));
                int iw = 0, ih = 0;
                SDL_Texture* itx =
                    textTexture(idx, fontPx, kMonText[0], kMonText[1],
                                kMonText[2], &iw, &ih, true);
                blit(itx, body.x + S(2) + innerPad, ry + (rowH - ih) / 2, iw,
                     ih);
                const int vx = body.x + S(2) + innerPad + iw + 2 * S(3);
                const int vw2 =
                    std::max(S(40), body.x + body.w - sbW - S(2) - vx -
                                        S(3));
                SDL_Rect vb{vx, ry + (rowH - chipH) / 2, vw2, chipH};
                roundedBox(renderer_, vb, rad, chip[0], chip[1], chip[2],
                           255, kMonBorder[0], kMonBorder[1], kMonBorder[2],
                           kMonBorder[3]);
                const std::u16string item =
                    list ? monitorText(list->get0(i), false)
                         : std::u16string();
                int tw = 0, th = 0;
                SDL_Texture* tt =
                    textTexture(item, fontPx, 0xFF, 0xFF, 0xFF, &tw, &th);
                SDL_Rect clip{vb.x + 1, vb.y, std::max(1, vb.w - 2), vb.h};
                SDL_RenderSetClipRect(renderer_, &clip);
                blit(tt, vb.x + innerPad + 1, vb.y + (chipH - th) / 2,
                     std::min(tw, std::max(1, vb.w - 2 * innerPad - 2)), th);
                SDL_RenderSetClipRect(renderer_, &body);
            }
            SDL_RenderSetClipRect(renderer_, nullptr);
            if (scroll) {
                const int trackX = body.x + body.w - sbW;
                SDL_Rect tr{trackX, body.y, sbW, body.h};
                SDL_SetRenderDrawColor(renderer_, 0xCE, 0xCD, 0xCE, 255);
                SDL_RenderFillRect(renderer_, &tr);
                const int thumbH =
                    std::max(S(12), body.h * visible / int(rows));
                SDL_Rect tb{trackX, body.y, sbW, thumbH};
                SDL_SetRenderDrawColor(renderer_, 0x9E, 0x9D, 0x9E, 255);
                SDL_RenderFillRect(renderer_, &tb);
            }
            continue;
        }

        if (rec.mode == "large") {
            // ---- 大表示: カテゴリ色の箱 + 白 16px の値のみ ----
            const std::u16string val = monitorText(rec.value, true);
            int vw = 0, vh = 0;
            SDL_Texture* vt = textTexture(val, largePx, 0xFF, 0xFF, 0xFF,
                                          &vw, &vh);
            const int w = std::max(S(48) + S(8), vw + S(8));
            const int h = std::max(S(22), vh + S(4));
            SDL_Rect box{mx0, my0, w, h};
            roundedBox(renderer_, box, rad, chip[0], chip[1], chip[2], 255,
                       kMonBorder[0], kMonBorder[1], kMonBorder[2],
                       kMonBorder[3]);
            blit(vt, mx0 + (w - vw) / 2, my0 + (h - vh) / 2, vw, vh);
            continue;
        }

        // ---- 通常 / スライダ ----
        const std::u16string val = monitorText(rec.value, true);
        int lw = 0, lh = 0, vw = 0, vh = 0;
        SDL_Texture* lt = textTexture(label, fontPx, kMonText[0],
                                      kMonText[1], kMonText[2], &lw, &lh,
                                      true);
        SDL_Texture* vt =
            textTexture(val, fontPx, 0xFF, 0xFF, 0xFF, &vw, &vh);
        const bool slider = rec.mode == "slider";
        const int rowHH = std::max({lh, vh, lineH});
        const int chipW = std::max(vw + 2 * S(2), S(40));
        const int sliderRow = slider ? std::max(S(18), S(16)) : 0;
        const int w = pad + mar + lw + 2 * mar + chipW + mar + pad;
        const int h = pad + rowHH + sliderRow + pad;
        SDL_Rect box{mx0, my0, w, h};
        roundedBox(renderer_, box, rad, kMonBg[0], kMonBg[1], kMonBg[2], 255,
                   kMonBorder[0], kMonBorder[1], kMonBorder[2],
                   kMonBorder[3]);
        blit(lt, mx0 + pad + mar, my0 + pad + (rowHH - lh) / 2, lw, lh);
        const int chipX = mx0 + pad + mar + lw + 2 * mar;
        fillRoundedRect(renderer_, SDL_Rect{chipX, my0 + pad, chipW, rowHH},
                        rad, chip[0], chip[1], chip[2], 255);
        blit(vt, chipX + (chipW - vw) / 2, my0 + pad + (rowHH - vh) / 2, vw,
             vh);
        if (slider) {
            // Scratch の slider は素の <input type=range>（ブラウザ既定の
            // 見た目）: 灰色トラック + 青いノブ。
            const int knobR = std::max(3, S(7));
            const int trackH = std::max(2, S(4));
            const int trackX = mx0 + pad + knobR;
            const int trackW = std::max(1, w - 2 * pad - 2 * knobR);
            const int cy = my0 + pad + rowHH + sliderRow / 2;
            fillRoundedRect(renderer_,
                            SDL_Rect{trackX, cy - trackH / 2, trackW, trackH},
                            trackH / 2, 0xD3, 0xD3, 0xD3, 255);
            const double range = rec.sliderMax - rec.sliderMin;
            double frac = range != 0
                              ? (cast::toNumber(rec.value) - rec.sliderMin) /
                                    range
                              : 0;
            if (rec.isDiscrete) {
                const double step = range != 0 ? 1.0 / range : 0;
                frac = step != 0 ? std::round(frac / step) * step : frac;
            }
            frac = std::clamp(frac, 0.0, 1.0);
            const int kx = trackX + static_cast<int>(frac * (trackW - 1));
            fillDisc(renderer_, kx, cy, knobR, 0x4C, 0x97, 0xFF, 255);
            if (sliderVar_) fillDisc(renderer_, kx, cy, knobR, 0x42, 0x80,
                                     0xD7, 255);
            sliderRects_[rec.id] = IRect{mx0 + pad, cy - sliderRow / 2,
                                         w - 2 * pad, sliderRow};
            sliderTravel_[rec.id] = {trackX, trackW};
        }
    }
}

// ---- ask and wait 入力バー（ステージ下端のオーバレイ）-------------------

namespace {
constexpr double kAskBarH = 40.0;   // 論理 px
}

static int askBarHeightPx(const IRect& stageRect, int stageH) {
    double scr = stageRect.h / double(stageH);
    return static_cast<int>(kAskBarH * scr);
}

bool SdlRenderer::askHitTest(int mx, int my) const {
    if (!askActive_) return false;
    int bh = askBarHeightPx(stageRect_, stageH_);
    return mx >= stageRect_.x && mx < stageRect_.x + stageRect_.w &&
           my >= stageRect_.y + stageRect_.h - bh &&
           my < stageRect_.y + stageRect_.h;
}

void SdlRenderer::askSubmit() {
    std::u16string ans = askInput_;
    askActive_ = false;
    askInput_.clear();
    askCaret_ = 0;
    SDL_StopTextInput();
    rt_->emitAnswer(ans);   // 次の質問があれば onQuestion で再度アクティブ化
}

void SdlRenderer::drawAskBar() {
    RenderProfileTimer timing(profileActive_, frameProfile_.uiMs);
    if (!askActive_) return;
    double scr = stageRect_.h / double(stageH_);
    int barH = askBarHeightPx(stageRect_, stageH_);
    SDL_Rect bar{stageRect_.x, stageRect_.y + stageRect_.h - barH,
                 stageRect_.w, barH};
    SDL_SetRenderDrawColor(renderer_, 0x4a, 0x54, 0x64, 235);
    SDL_RenderFillRect(renderer_, &bar);
    // 上端の区切り線
    SDL_SetRenderDrawColor(renderer_, 0x2e, 0x36, 0x44, 255);
    SDL_RenderDrawLine(renderer_, bar.x, bar.y, bar.x + bar.w - 1, bar.y);

    FontRenderer* fr = FontRenderer::get();
    if (!fr->ok()) return;
    int px = std::max(10, static_cast<int>(13 * scr));
    int pad = static_cast<int>(8 * scr);
    int fx = bar.x + pad;
    int fw = bar.w - 2 * pad;
    if (!askQuestion_.empty()) {
        int tw = 0, th = 0;
        SDL_Texture* q =
            textTexture(askQuestion_, px, 0xe6, 0xf0, 0xff, &tw, &th);
        if (q) {
            int qw = std::min(tw, fw * 3 / 5);
            SDL_Rect qs{0, 0, qw, th};
            SDL_Rect qd{fx, bar.y + (barH - th) / 2, qw, th};
            SDL_RenderCopy(renderer_, q, &qs, &qd);
            fx += qw + pad;
            fw -= qw + pad;
        }
    }
    // 送信ボタン（右端の緑円 + チェック）
    int btnR = (barH - pad) / 2;
    int bcx = bar.x + bar.w - pad - btnR;
    int bcy = bar.y + barH / 2;
    askSubmitRect_ = IRect{bcx - btnR - 2, bcy - btnR - 2,
                           2 * btnR + 4, 2 * btnR + 4};
    fw -= 2 * btnR + pad;
    // 入力フィールド（丸角白）
    SDL_Rect field{fx, bar.y + pad / 2, fw, barH - pad};
    askFieldRect_ = IRect{field.x, field.y, field.w, field.h};
    roundedBox(renderer_, field, field.h / 3, 255, 255, 255, 255,
               0x8b, 0x95, 0xa5, 255);
    SDL_SetTextInputRect(&field);

    int tx = field.x + static_cast<int>(6 * scr);
    int maxTw = field.w - 2 * static_cast<int>(6 * scr);
    // カーソル位置 = カーソル前方テキスト幅
    int cw = 0, ch2 = 0;
    std::u16string before = askInput_.substr(0, askCaret_);
    textTexture(before, px, 0, 0, 0, &cw, &ch2);
    int tw = 0, th = 0;
    SDL_Texture* it =
        textTexture(askInput_, px, 0x2e, 0x2e, 0x2e, &tw, &th);
    int scroll = std::max(0, cw - maxTw);   // カーソルを常に表示
    if (it) {
        int vw = std::min(tw - scroll, maxTw);
        if (vw > 0) {
            SDL_Rect ss{scroll, 0, vw, th};
            SDL_Rect sd{tx, field.y + (field.h - th) / 2, vw, th};
            SDL_RenderCopy(renderer_, it, &ss, &sd);
        }
    }
    // カーソル（点滅、ブランドカラーで太め）
    if ((SDL_GetTicks() / 530) % 2 == 0) {
        int cx = tx + cw - scroll;
        SDL_Rect caret{cx, field.y + static_cast<int>(4 * scr),
                       std::max(2, static_cast<int>(1.5 * scr)),
                       field.h - 2 * static_cast<int>(4 * scr)};
        SDL_SetRenderDrawColor(renderer_, 0x4c, 0x97, 0xff, 255);
        SDL_RenderFillRect(renderer_, &caret);
    }
    // ✓ ボタン
    {
        int hov = 0;
        { int mx2 = 0, my2 = 0; SDL_GetMouseState(&mx2, &my2);
          const IRect& sr = askSubmitRect_;
          hov = (mx2 >= sr.x && mx2 < sr.x + sr.w &&
                 my2 >= sr.y && my2 < sr.y + sr.h) ? 1 : 0; }
        fillDisc(renderer_, bcx, bcy, btnR, hov ? 0x4f : 0x45,
                 hov ? 0xb5 : 0x9f, hov ? 0x4f : 0x45, 255);
        // チェックマーク
        SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
        int s = btnR;
        for (int i = -std::max(1, s / 8); i <= std::max(1, s / 8); ++i) {
            SDL_RenderDrawLine(renderer_, bcx - s / 2 + i / 2,
                               bcy, bcx - s / 6 + i / 2, bcy + s / 2);
            SDL_RenderDrawLine(renderer_, bcx - s / 6 + i / 2,
                               bcy + s / 2, bcx + s / 2 + i / 2,
                               bcy - s / 3);
        }
    }
}

// ---- スライダモニタ -------------------------------------------------------

bool SdlRenderer::sliderHitTest(int mx, int my) {
    for (auto& [id, r] : sliderRects_) {
        if (mx < r.x || mx >= r.x + r.w || my < r.y || my >= r.y + r.h)
            continue;
        auto it = rt_->monitorState.records.find(id);
        if (it == rt_->monitorState.records.end()) continue;
        const MonitorRecord& rec = it->second;
        // モニタ対象ターゲットの解決（list 描画と同規則）
        Target* mt = nullptr;
        if (!rec.targetId.empty())
            mt = rt_->getTargetById(rec.targetId);
        if (!mt && !rec.spriteName.empty())
            for (Target* t2 : rt_->targets) {
                if (t2->sprite && t2->isOriginal &&
                    t2->getName() == rec.spriteName) {
                    mt = t2;
                    break;
                }
            }
        if (!mt) mt = rt_->getTargetForStage();
        if (!mt) continue;
        std::u16string name;
        for (auto& [pk, pv] : rec.params) { name = pv; break; }
        Variable* var =
            mt->lookupVariableByNameAndType(name, Variable::kScalarType);
        if (!var || var->isCloud) continue;
        sliderVar_ = var;
        sliderMin_ = rec.sliderMin;
        sliderMax_ = rec.sliderMax;
        sliderDiscrete_ = rec.isDiscrete;
        auto tr = sliderTravel_.find(id);
        if (tr != sliderTravel_.end()) {
            sliderX0_ = tr->second.first;
            sliderW_ = tr->second.second;
        } else {
            sliderX0_ = r.x;
            sliderW_ = r.w;
        }
        sliderDragTo(mx);
        return true;
    }
    return false;
}

void SdlRenderer::sliderDragTo(int mx) {
    if (!sliderVar_) return;
    double frac =
        sliderW_ > 0 ? (mx - sliderX0_) / double(sliderW_) : 0.0;
    frac = std::clamp(frac, 0.0, 1.0);
    double v = sliderMin_ + frac * (sliderMax_ - sliderMin_);
    if (sliderDiscrete_) v = std::round(v);
    sliderVar_->value = Value::num(v);
}

void SdlRenderer::drawUiChrome() {
    RenderProfileTimer timing(profileActive_, frameProfile_.uiMs);
    int hov = -1;
    {
        int mx = 0, my = 0;
        SDL_GetMouseState(&mx, &my);
        if (hitChrome(mx, my, hov)) { /* hov set */ }
        else hov = -1;
    }
    int rad = std::max(3, flagRect_[2] / 5);

    // green flag ボタン
    {
        SDL_Rect r{flagRect_[0], flagRect_[1], flagRect_[2], flagRect_[3]};
        uint8_t bg = hov == 0 ? 255 : 235;
        roundedBox(renderer_, r, rad, bg, bg, bg, 235,
                   0x94, 0xa0, 0xae, 200);
        int w = r.w;
        int poleX = r.x + w * 5 / 16, poleY = r.y + w * 3 / 16;
        int poleH = w * 5 / 8, poleW = std::max(2, w / 14);
        // 旗（右向きペナント: ポール右に三角旗＋左下の切れ込み）
        uint8_t fr, fg, fb;
        if (rt_->turboMode) { fr = 0xff; fg = 0xa0; fb = 0x1e; }
        else                { fr = 0x45; fg = 0x9f; fb = 0x45; }
        SDL_SetRenderDrawColor(renderer_, fr, fg, fb, 255);
        int flagH = w * 3 / 8;
        int flagW = w * 7 / 16;
        for (int dy = 0; dy < flagH; ++dy) {
            // 上辺と下辺が右端で尖る三角旗
            int t = dy < flagH / 2 ? dy : flagH - dy;
            int hw = flagW - (flagH / 2 - t) * flagW / (flagH / 2 + 1);
            if (hw < 0) hw = 0;
            SDL_RenderDrawLine(renderer_, poleX + poleW - 1,
                               poleY + dy,
                               poleX + poleW - 1 + hw, poleY + dy);
        }
        // ポール
        SDL_SetRenderDrawColor(renderer_, 0x5a, 0x6a, 0x7e, 255);
        SDL_Rect pole{poleX, poleY, poleW, poleH};
        SDL_RenderFillRect(renderer_, &pole);
        fillDisc(renderer_, poleX + poleW / 2, poleY + poleH, poleW);
    }
    // stop ボタン
    {
        SDL_Rect r{stopRect_[0], stopRect_[1], stopRect_[2], stopRect_[3]};
        uint8_t bg = hov == 1 ? 255 : 235;
        roundedBox(renderer_, r, rad, bg, bg, bg, 235,
                   0x94, 0xa0, 0xae, 200);
        int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        int rad2 = r.w * 5 / 16;
        SDL_SetRenderDrawColor(renderer_, 0xc0, 0x30, 0x30, 255);
        fillOctagon(renderer_, cx, cy, rad2);
        SDL_SetRenderDrawColor(renderer_, 0xec, 0x59, 0x59, 255);
        fillOctagon(renderer_, cx, cy, rad2 - std::max(1, r.w / 18));
    }
}

bool SdlRenderer::hitChrome(int mx, int my, int& which) const {
    if (mx >= flagRect_[0] && mx < flagRect_[0] + flagRect_[2] &&
        my >= flagRect_[1] && my < flagRect_[1] + flagRect_[3]) {
        which = 0;
        return true;
    }
    if (mx >= stopRect_[0] && mx < stopRect_[0] + stopRect_[2] &&
        my >= stopRect_[1] && my < stopRect_[1] + stopRect_[3]) {
        which = 1;
        return true;
    }
    return false;
}

void SdlRenderer::setTitle(const char* title) {
    if (window_ && title) SDL_SetWindowTitle(window_, title);
}

bool SdlRenderer::savePPMAsync(const char* path) {
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2) && defined(XYO_PEN_GL)
    if (!asyncPpm_)
        asyncPpm_.reset(new render::GlAsyncPpmCapture());
    return asyncPpm_->capture(renderer_, path);
#else
    (void)path;
    return false;
#endif
}

bool SdlRenderer::flushPPMAsync() {
#if defined(XYO_NVSDK_DLSS_VK) && defined(__linux__) && defined(XYO_HAVE_SDL2) && defined(XYO_PEN_GL)
    if (!asyncPpm_) return true;
    // Fault injection: mimic the owner unbinding (but not destroying)
    // the SDL GL context before shutdown. This must remain test-only.
    const char* unbind = std::getenv("XYO_SHOT_ASYNC_TEST_UNBIND_CONTEXT");
    bool testUnbindOk = true;
    if (unbind && unbind[0] == '1' && window_ && sdlGlCtx_) {
        testUnbindOk = SDL_GL_MakeCurrent(window_, nullptr) == 0;
        if (!testUnbindOk)
            std::fprintf(stderr, "[async PPM] test context unbind failed: %s\n",
                         SDL_GetError());
    }
    // Optional fault injection: temporarily switch to the independent
    // GL Pen context, verifying that cleanup does not use foreign names.
    const char* foreign = std::getenv("XYO_SHOT_ASYNC_TEST_FOREIGN_CONTEXT");
    if (foreign && foreign[0] == '1') {
        if (!window_ || !glPen_ || !glPen_->ctx ||
            SDL_GL_MakeCurrent(window_, glPen_->ctx) != 0) {
            std::fprintf(stderr,
                "[async PPM] test foreign context switch failed: %s\n",
                SDL_GetError());
            testUnbindOk = false;
        } else {
            std::fprintf(stderr,
                "[async PPM] test foreign GL context made current\n");
        }
    }
    // The capture stores the *actual* context that owns its PBOs, rather
    // than assuming sdlGlCtx_ always matches SDL's active renderer.
    const SDL_GLContext owner = asyncPpm_->ownerContext();
    const char* skipRestore = std::getenv("XYO_SHOT_ASYNC_TEST_SKIP_RESTORE");
    if (!(skipRestore && skipRestore[0] == '1') &&
        window_ && owner && SDL_GL_GetCurrentContext() != owner &&
        SDL_GL_MakeCurrent(window_, owner) != 0) {
        std::fprintf(stderr,
            "[async PPM] cannot restore capture GL context: %s\n",
            SDL_GetError());
    }
    // finish() rejects a missing/foreign context, rather than issuing
    // GL commands against unrelated or already invalid objects.
    const bool result = asyncPpm_->finish();
    asyncPpm_.reset();
    return result && testUnbindOk;
#else
    return true;
#endif
}

bool SdlRenderer::captureRGBA(std::vector<uint8_t>& out, int& width, int& height) {
    width = 0;
    height = 0;
    if (!renderer_) return false;
    SDL_GetRendererOutputSize(renderer_, &width, &height);
    if (width <= 0 || height <= 0) return false;
    out.resize(static_cast<size_t>(width) * height * 4);
    return SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_RGBA32,
                                out.data(), width * 4) == 0;
}

bool SdlRenderer::savePPM(const char* path) {
    if (!renderer_) return false;
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(renderer_, &w, &h);
    if (w <= 0 || h <= 0) return false;
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    if (SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_RGBA32,
                             px.data(), w * 4) != 0)
        return false;
    FILE* f = fopenUtf8(path, "wb");
    if (!f) return false;
    // Write one RGB row at a time. Per-channel fputc costs millions of
    // libc calls at DLSS output resolutions (and dominates capture time).
    // Keep only a single scanline of conversion storage.
    bool ok = std::fprintf(f, "P6\n%d %d\n255\n", w, h) >= 0;
    std::vector<uint8_t> rgbRow(static_cast<size_t>(w) * 3);
    for (int y = 0; y < h && ok; ++y) {
        const uint8_t* src = px.data() + static_cast<size_t>(y) * w * 4;
        for (int x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(x);
            rgbRow[i * 3 + 0] = src[i * 4 + 0];
            rgbRow[i * 3 + 1] = src[i * 4 + 1];
            rgbRow[i * 3 + 2] = src[i * 4 + 2];
        }
        ok = std::fwrite(rgbRow.data(), 1, rgbRow.size(), f) ==
             rgbRow.size();
    }
    if (std::fclose(f) != 0) ok = false;
    return ok;
}

// ================================================================ 入力 ===

void SdlRenderer::updateCursor(int mx, int my) {
    SDL_Cursor* want = curArrow_;
    if (askActive_) {
        const IRect& f = askFieldRect_, &s = askSubmitRect_;
        if (mx >= s.x && mx < s.x + s.w && my >= s.y && my < s.y + s.h)
            want = curHand_;
        else if (mx >= f.x && mx < f.x + f.w && my >= f.y &&
                 my < f.y + f.h)
            want = curIbeam_;
    }
    if (want == curArrow_) {
        int w2;
        if (hitChrome(mx, my, w2)) want = curHand_;
        else {
            for (auto& [id, r] : sliderRects_)
                if (mx >= r.x && mx < r.x + r.w && my >= r.y &&
                    my < r.y + r.h) {
                    want = curHand_;
                    break;
                }
        }
    }
    if (want == curArrow_ && (dragTarget_ || sliderVar_))
        want = curHand_;
    else if (want == curArrow_) {
        int id = pick(mx - stageRect_.x, my - stageRect_.y);
        for (Target* t : rt_->targets)
            if (t->drawableID == id && t->draggable && t->visible) {
                want = curHand_;
                break;
            }
    }
    if (want != curActive_) {
        SDL_SetCursor(want ? want : curArrow_);
        curActive_ = want ? want : curArrow_;
    }
}

void SdlRenderer::postMouse(int mx, int my, bool hasDown, bool down,
                            int button, bool wasDragged) {
    Mouse::PostData pd;
    pd.x = mx - stageRect_.x;
    pd.y = my - stageRect_.y;
    pd.canvasWidth = stageRect_.w;
    pd.canvasHeight = stageRect_.h;
    pd.hasXY = true;
    pd.hasIsDown = hasDown;
    pd.isDown = down;
    pd.button = button;
    pd.wasDragged = wasDragged;
    rt_->ioDevices.mouse.postData(pd);
}

// window px → scratch 座標（ドラッグ位置計算用。丸めなし）
static void winToScratch(const IRect& r, int stageW, int stageH,
                         int wx, int wy, double& sx, double& sy) {
    sx = (wx - r.x) / double(r.w) * stageW - stageW / 2.0;
    sy = stageH / 2.0 - (wy - r.y) / double(r.h) * stageH;
}

// ask 入力中のキー編集（UTF-16 サロゲートペア対応）。
void SdlRenderer::askEditKey(int sym) {
    auto& input = askInput_;
    auto& caret = askCaret_;
    switch (sym) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        askSubmit();
        return;
    case SDLK_BACKSPACE:
        if (caret > 0) {
            size_t n = 1;
            if (caret >= 2 && input[caret - 1] >= 0xDC00 &&
                input[caret - 1] <= 0xDFFF &&
                input[caret - 2] >= 0xD800 && input[caret - 2] <= 0xDBFF)
                n = 2;   // サロゲートペア
            input.erase(caret - n, n);
            caret -= n;
        }
        return;
    case SDLK_DELETE:
        if (caret < input.size()) {
            size_t n = 1;
            if (input[caret] >= 0xD800 && input[caret] <= 0xDBFF &&
                caret + 1 < input.size()) n = 2;
            input.erase(caret, n);
        }
        return;
    case SDLK_LEFT:
        if (caret > 0) {
            --caret;
            if (caret > 0 && input[caret] >= 0xDC00 && input[caret] <= 0xDFFF)
                --caret;
        }
        return;
    case SDLK_RIGHT:
        if (caret < input.size()) {
            ++caret;
            if (caret < input.size() && input[caret] >= 0xDC00 &&
                input[caret] <= 0xDFFF)
                ++caret;
        }
        return;
    case SDLK_HOME: caret = 0; return;
    case SDLK_END: caret = input.size(); return;
    default: return;   // 入力中は他キーはランタイムへ流さない
    }
}

bool SdlRenderer::pollEvents() {
    SDL_Event ev;
    while (SDL_PollEvent(&ev))
        if (!handleEvent(ev)) return false;
    return true;
}

bool SdlRenderer::handleEvent(const SDL_Event& ev) {
    switch (ev.type) {
    case SDL_QUIT:
        return false;
    case SDL_WINDOWEVENT:
        if (ev.window.event == SDL_WINDOWEVENT_RESIZED ||
            ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            recomputeViewport();
        else if (ev.window.event == SDL_WINDOWEVENT_CLOSE)
            return false;
        break;
    case SDL_TEXTINPUT:
        if (askActive_) {
            std::u16string ins = utf8ToU16(ev.text.text);
            askInput_.insert(askCaret_, ins);
            askCaret_ += ins.size();
        }
        break;
    case SDL_MOUSEMOTION:
        updateCursor(ev.motion.x, ev.motion.y);
        postMouse(ev.motion.x, ev.motion.y, false, false, 0);
        if (sliderVar_) sliderDragTo(ev.motion.x);
        if (dragTarget_) {
            if (ev.motion.state & SDL_BUTTON_LMASK) {
                dragMoved_ = true;
                double sx, sy;
                winToScratch(stageRect_, stageW_, stageH_,
                             ev.motion.x, ev.motion.y, sx, sy);
                dragTarget_->setXY(sx + dragOffX_, sy + dragOffY_,
                                   true);
            }
        } else if (ev.motion.state & SDL_BUTTON_LMASK) {
            dragMoved_ = true;
        }
        break;
    case SDL_MOUSEBUTTONDOWN: {
        int which;
        if (ev.button.button == SDL_BUTTON_LEFT &&
            hitChrome(ev.button.x, ev.button.y, which)) {
            if (which == 0) {
                SDL_Keymod mod = SDL_GetModState();
                if (mod & KMOD_SHIFT) rt_->turboMode = true;
                rt_->greenFlag();
            } else {
                rt_->stopAll();
            }
            break;
        }
        dragMoved_ = false;
        if (ev.button.button == SDL_BUTTON_LEFT) {
            // ✓送信ボタン
            if (askActive_) {
                const IRect& sr = askSubmitRect_;
                if (ev.button.x >= sr.x && ev.button.x < sr.x + sr.w &&
                    ev.button.y >= sr.y && ev.button.y < sr.y + sr.h) {
                    askSubmit();
                    break;
                }
            }
            // UI 要素のクリックはステージ入力を消費（isDown を流さない）
            if (askHitTest(ev.button.x, ev.button.y) ||
                sliderHitTest(ev.button.x, ev.button.y)) {
                postMouse(ev.button.x, ev.button.y, false, false, 0);
                break;
            }
            // ドラッグ可能スプライトの掴み（クリックハットは mouse-up
            // で postData 側が判定するため postMouse は通常経路）
            int id = pick(ev.button.x - stageRect_.x,
                          ev.button.y - stageRect_.y);
            Target* pt = nullptr;
            for (Target* t : rt_->targets)
                if (t->drawableID == id) { pt = t; break; }
            if (pt && !pt->isStage && pt->draggable && pt->visible) {
                dragTarget_ = pt;
                pt->dragging = true;
                double sx, sy;
                winToScratch(stageRect_, stageW_, stageH_,
                             ev.button.x, ev.button.y, sx, sy);
                dragOffX_ = pt->x - sx;
                dragOffY_ = pt->y - sy;
            }
        }
        postMouse(ev.button.x, ev.button.y, true, true,
                  ev.button.button);
        break;
    }
    case SDL_MOUSEBUTTONUP: {
        if (ev.button.button == SDL_BUTTON_LEFT) {
            if (dragTarget_) {
                dragTarget_->dragging = false;
                dragTarget_ = nullptr;
            }
            sliderVar_ = nullptr;
        }
        postMouse(ev.button.x, ev.button.y, true, false,
                  ev.button.button, dragMoved_);
        dragMoved_ = false;
        break;
    }
    case SDL_MOUSEWHEEL:
        rt_->ioDevices.mouseWheel.postData(ev.wheel.preciseX,
                                           -ev.wheel.preciseY);
        break;
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        if (ev.type == SDL_KEYDOWN && !ev.key.repeat &&
            ev.key.keysym.sym == SDLK_F5) {
            hotSaveRequested_ = true;
            break;
        }
        if (ev.key.keysym.sym == SDLK_F5) break;
        if (askActive_) {   // 入力中はキーをランタイムへ流さず全て消費
            if (ev.type == SDL_KEYDOWN)
                askEditKey(ev.key.keysym.sym);
            break;
        }
        if (ev.type == SDL_KEYDOWN && ev.key.repeat) break;
        std::string name = SDL_GetKeyName(ev.key.keysym.sym);
        // SDL 名 → Scratch 名（keyStringToScratchKey が解釈する形式）
        std::u16string key;
        if (name == "Space") key = u" ";
        else if (name == "Return" || name == "Keypad Enter")
            key = u"Enter";
        else if (name.size() == 1 && name[0] >= 'A' && name[0] <= 'Z')
            key = char16_t(name[0] - 'A' + 'a');
        else {
            std::string utf8 = name;
            key.assign(utf8.begin(), utf8.end());
        }
        rt_->ioDevices.keyboard.postData(key, ev.type == SDL_KEYDOWN,
                                         ev.key.keysym.sym);
        break;
    }
    default:
        break;
    }
    return true;
}

} // namespace xyo

#endif // XYO_HAVE_SDL2
