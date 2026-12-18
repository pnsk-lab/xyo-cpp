// Browser runtime bridge for the current xyo-cpp tree.
// Adapted to the xyo-editor unified host contract (MIT).
#include "engine/runtime.hpp"
#include "engine/sequencer.hpp"
#include "engine/thread.hpp"
#include "core/rng.hpp"
#include "jit/jit.hpp"
#include "load/sb3.hpp"
#include "model/target.hpp"
#include "core/cast.hpp"
#include "core/sstr.hpp"
#include "model/variable.hpp"
#include "browser_scene.hpp"
#include "browser_audio.hpp"
#ifdef XYO_HAVE_SDL2
#include "render/sdl_renderer.hpp"
#include <SDL.h>
#endif
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <emscripten.h>

extern "C" void xyo_llvm_release(uint32_t handle);
extern "C" void xyo_webgpu_warmup();

namespace {
struct Instance {
    std::unique_ptr<xyo::Runtime> runtime = std::make_unique<xyo::Runtime>();
    std::unique_ptr<xyo::browser::SceneRenderer> scene;
#ifdef XYO_HAVE_SDL2
    std::unique_ptr<xyo::SdlRenderer> exactScene;
#endif
    std::unique_ptr<xyo::browser::AudioBank> audio;
    bool exactRenderer = false;
    bool loaded = false;
    std::string error;
    std::string snapshot;
    std::vector<uint8_t> framePixels;
    int frameWidth = 0;
    int frameHeight = 0;
    uint32_t frameSerial = 0;
    bool frameCaptureEnabled = false;
};
std::map<uint32_t, std::unique_ptr<Instance>> instances;
uint32_t nextHandle = 1;
bool busy = false;
struct Enter {
    bool acquired = false;
    Enter() { if (!busy) { busy = true; acquired = true; } }
    ~Enter() { if (acquired) busy = false; }
};
Instance* find(uint32_t handle) {
    auto it = instances.find(handle);
    return it == instances.end() ? nullptr : it->second.get();
}
std::string quote(std::string_view str) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : str) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(char(c)); }
        else if (c < 0x20) {
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else out.push_back(char(c));
    }
    return out + "\"";
}
} // namespace

#ifdef XYO_HAVE_SDL2
EM_JS(int, xyo_browser_has_sdl_canvas, (), {
    const doc = globalThis.document;
    return doc && typeof doc.querySelector === 'function' &&
        doc.querySelector('#canvas') ? 1 : 0;
});
#endif

extern "C" {

// Called by the vendored LLVM side-module host; both ABIs use one guard.
int xyo_browser_internal_enter() {
    if (busy) return 0;
    busy = true;
    return 1;
}
void xyo_browser_internal_leave() { busy = false; }
xyo::Runtime* xyo_browser_internal_runtime(uint32_t handle) {
    auto* entry = find(handle);
    return entry && entry->loaded ? entry->runtime.get() : nullptr;
}
void xyo_browser_internal_error(uint32_t handle, const char* error) {
    if (auto* entry = find(handle)) entry->error = error ? error : "";
}
void xyo_browser_internal_clear(uint32_t handle) {
    if (auto* entry = find(handle)) entry->error.clear();
}

// A runtime-derived ABI descriptor. The browser compares every field with
// the LLVM compiler's metadata before loading code that shares our memory.
const char* xyo_browser_abi_descriptor() {
    static const std::string abi = [] {
        std::string out = "xyo-browser-ir-abi-v2";
        auto add = [&](const char* key, size_t n) {
            out += ';'; out += key; out += '='; out += std::to_string(n);
        };
        add("ptr_size", sizeof(void*)); add("ptr_align", alignof(void*));
        add("ctx_size", sizeof(xyo::JitCtx)); add("ctx_align", alignof(xyo::JitCtx));
        add("ctx_thread", offsetof(xyo::JitCtx, thread));
        add("ctx_target", offsetof(xyo::JitCtx, target));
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
        add("variable_size", sizeof(xyo::Variable));
        add("variable_align", alignof(xyo::Variable));
        add("variable_value", offsetof(xyo::Variable, value));
        add("variable_list", offsetof(xyo::Variable, list));
        add("value_size", sizeof(xyo::Value)); add("value_align", alignof(xyo::Value));
        add("sstr_size", sizeof(xyo::SStr)); add("sstr_align", alignof(xyo::SStr));
        add("sstr_len", offsetof(xyo::SStr, len));
        add("sstr_num_cache", offsetof(xyo::SStr, numCache));
        add("sstr_num_state", offsetof(xyo::SStr, numState));
        auto addHex = [&](const char* key, uint64_t bits) {
            char buf[17]; std::snprintf(buf, sizeof(buf), "%016llx",
                static_cast<unsigned long long>(bits));
            out += ';'; out += key; out += '='; out += buf;
        };
        addHex("tag_base", xyo::val::kTagBase);
        addHex("tag_str", xyo::val::kTagStr);
        addHex("tag_color", xyo::val::kTagColor);
        addHex("tag_nan", xyo::val::kNan);
        addHex("tag_false", xyo::val::kFalse);
        addHex("tag_true", xyo::val::kTrue);
        addHex("tag_emptystr", xyo::val::kEmptyStr);
        addHex("tag_undefined", xyo::val::kUndefined);
        addHex("tag_ptrmask", xyo::val::kPtrMask);
        out += ";helper_xyo_varslot_init=void(ptr,i64,ptr,ptr,i32)";
        out += ";helper_xyo_to_num=double(i64)";
        return out;
    }();
    return abi.c_str();
}

uint32_t xyo_browser_create() {
    Enter lock;
    if (!lock.acquired || !nextHandle) return 0;
    // Native ORC/fibers are unavailable in browser wasm, but the WASM HotSpot
    // backend is explicitly designed for this host. Keep it enabled; LLVM
    // side-module execution is layered separately by llvm_host_abi.cpp.
    xyo::setJitMode(xyo::JitMode::HotSpot);
    xyo_webgpu_warmup();
    uint32_t handle = nextHandle++;
    instances[handle] = std::make_unique<Instance>();
    return handle;
}
int xyo_browser_destroy(uint32_t handle) {
    // Release while runtime and its GC-root providers are still alive.
    xyo_llvm_release(handle);
    Enter lock;
    if (!lock.acquired) return 0;
    return instances.erase(handle) ? 1 : 0;
}
int xyo_browser_load_sb3(uint32_t handle, const uint8_t* data, size_t length) {
    xyo_llvm_release(handle);
    Enter lock;
    if (!lock.acquired || !data || !length || length > 16u * 1024u * 1024u) return 0;
    auto* instance = find(handle);
    if (!instance) return 0;
    instance->loaded = false;
    auto fresh = std::make_unique<xyo::Runtime>();
    auto result = xyo::loadSb3File(*fresh, data, length);
    if (!result.ok) { instance->error = result.error; return 0; }
    // The new SDL renderer must not coexist with the previous one on the
    // same canvas. Project parsing has already succeeded, so release the old
    // runtime-owned renderers before initializing the replacement renderer.
    instance->audio.reset();
    instance->scene.reset();
#ifdef XYO_HAVE_SDL2
    instance->exactScene.reset();
#endif
    instance->runtime.reset();
    auto scene = std::make_unique<xyo::browser::SceneRenderer>(*fresh);
    auto audio = std::make_unique<xyo::browser::AudioBank>(*fresh);
    fresh->renderer = scene.get();
    bool exact = false;
#ifdef XYO_HAVE_SDL2
    // In the browser player the host transfers the visible stage canvas to
    // this worker and installs Emscripten's small document/canvas shim before
    // loading the module. When that canvas is present, use xyo's real SDL
    // renderer rather than approximating Scratch rendering in JavaScript.
    // Node/headless tests have no canvas and intentionally keep the minimal
    // SceneRenderer fallback.
    std::unique_ptr<xyo::SdlRenderer> exactScene;
    if (xyo_browser_has_sdl_canvas()) {
        exactScene = std::make_unique<xyo::SdlRenderer>();
        if (exactScene->init(*fresh, 1)) {
            fresh->renderer = exactScene.get();
            exact = true;
            auto* renderer = exactScene.get();
            exactScene->setFrameCapture([instance, renderer] {
                if (!instance->frameCaptureEnabled) return;
                if (renderer->captureRGBA(instance->framePixels,
                                          instance->frameWidth,
                                          instance->frameHeight))
                    ++instance->frameSerial;
            });
        } else {
            exactScene.reset();
        }
    }
#endif
    if (!exact) scene->sync();
    instance->runtime = std::move(fresh);
    instance->scene = std::move(scene);
#ifdef XYO_HAVE_SDL2
    instance->exactScene = std::move(exactScene);
#endif
    instance->exactRenderer = exact;
    instance->audio = std::move(audio);
    instance->loaded = true;
    instance->error.clear();
    return 1;
}
int xyo_browser_green_flag(uint32_t handle) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded) return 0;
    instance->runtime->greenFlag();
    return 1;
}
int xyo_browser_clock(uint32_t handle, double ms) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded) return 0;
    instance->runtime->setClockOverride(ms);
    return 1;
}
int xyo_browser_work_passes(uint32_t handle, uint32_t passes) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->runtime || !instance->runtime->sequencer)
        return 0;
    instance->runtime->sequencer->deterministicWorkPassLimit = passes;
    if (passes) instance->runtime->sequencer->deterministicWorkNowMs = 0.0;
    return 1;
}
int xyo_browser_seed(uint32_t handle, double seed) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance) return 0;
    xyo::Rng::global().seed(static_cast<uint64_t>(seed));
    return 1;
}
int xyo_browser_step(uint32_t handle) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded) return 0;
    if (!instance->exactRenderer) instance->scene->sync();
#ifdef XYO_HAVE_SDL2
    // Native xyo play processes renderer/input events once per frame. Browser
    // input APIs queue equivalent SDL events; consume them at the same point
    // so draggable sprites, monitor sliders, chrome hit-testing and click
    // timing keep the exact renderer path instead of being approximated here.
    if (instance->exactRenderer && instance->exactScene)
        instance->exactScene->pollEvents();
#endif
    instance->runtime->step();
    if (!instance->exactRenderer) instance->scene->sync();
#ifdef XYO_HAVE_SDL2
    if (instance->exactRenderer && instance->exactScene)
        instance->exactScene->draw();
#endif
    return 1;
}
int xyo_browser_frame_capture(uint32_t handle, int enabled) {
    auto* instance = find(handle);
    if (!instance) return 0;
    instance->frameCaptureEnabled = enabled != 0;
    if (!instance->frameCaptureEnabled) {
        instance->framePixels.clear();
        instance->frameWidth = 0;
        instance->frameHeight = 0;
        instance->frameSerial = 0;
    }
    return 1;
}

const uint8_t* xyo_browser_frame_pixels(uint32_t handle) {
    auto* instance = find(handle);
    return instance && !instance->framePixels.empty()
        ? instance->framePixels.data() : nullptr;
}
int xyo_browser_frame_width(uint32_t handle) {
    auto* instance = find(handle);
    return instance ? instance->frameWidth : 0;
}
int xyo_browser_frame_height(uint32_t handle) {
    auto* instance = find(handle);
    return instance ? instance->frameHeight : 0;
}
int xyo_browser_frame_serial(uint32_t handle) {
    auto* instance = find(handle);
    return instance ? static_cast<int>(instance->frameSerial) : 0;
}

int xyo_browser_exact_renderer(uint32_t handle) {
    auto* instance = find(handle);
    return instance && instance->exactRenderer ? 1 : 0;
}
int xyo_browser_stage_width(uint32_t handle) {
    auto* instance = find(handle);
    return instance && instance->loaded ? instance->runtime->stageWidth : 0;
}
int xyo_browser_stage_height(uint32_t handle) {
    auto* instance = find(handle);
    return instance && instance->loaded ? instance->runtime->stageHeight : 0;
}
int xyo_browser_stop(uint32_t handle) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded) return 0;
    instance->runtime->stopAll();
#ifdef XYO_HAVE_SDL2
    // The browser only draws inside explicit step calls. A clone removed by
    // stopAll must disappear in the same stop response even though no next
    // animation-frame step will run.
    if (instance->exactRenderer && instance->exactScene)
        instance->exactScene->draw();
#endif
    return 1;
}
int xyo_browser_key(uint32_t handle, const char* key, int down, int keyCode) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded || !key) return 0;
    const size_t length = ::strnlen(key, 128);
    if (length == 128) return 0;
    instance->runtime->ioDevices.keyboard.postData(
        xyo::utf8ToU16(std::string_view(key, length)), down != 0, keyCode);
    return 1;
}
int xyo_browser_mouse(uint32_t handle, double x, double y, int down, int button, int hasDown) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded ||
        !std::isfinite(x) || !std::isfinite(y)) return 0;
    if (!instance->exactRenderer) instance->scene->sync();
#ifdef XYO_HAVE_SDL2
    if (instance->exactRenderer) {
        auto sdlButton = [](int browserButton) {
            if (browserButton == 0) return int(SDL_BUTTON_LEFT);
            if (browserButton == 1) return int(SDL_BUTTON_MIDDLE);
            if (browserButton == 2) return int(SDL_BUTTON_RIGHT);
            return std::clamp(browserButton + 1, 1, 255);
        };
        SDL_Event event{};
        if (hasDown) {
            event.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
            event.button.button = Uint8(sdlButton(button));
            event.button.state = down ? SDL_PRESSED : SDL_RELEASED;
            event.button.clicks = 1;
            event.button.x = Sint32(x);
            event.button.y = Sint32(y);
        } else {
            event.type = SDL_MOUSEMOTION;
            event.motion.state = down ? SDL_BUTTON_LMASK : 0;
            event.motion.x = Sint32(x);
            event.motion.y = Sint32(y);
        }
        // Browser input already arrives on the same serialized worker queue
        // as frame steps. Emscripten's SDL event queue is not reliable for
        // synthetic mouse events in a worker, so feed the exact renderer
        // directly while preserving its native hit-testing/dragging logic.
        return instance->exactScene->handleEvent(event) ? 1 : 0;
    }
#endif
    xyo::Mouse::PostData data;
    data.x = x; data.y = y; data.canvasWidth = instance->runtime->stageWidth;
    data.canvasHeight = instance->runtime->stageHeight;
    data.hasXY = true; data.hasIsDown = hasDown != 0;
    data.isDown = down != 0; data.button = button;
    instance->runtime->ioDevices.mouse.postData(data);
    return 1;
}
int xyo_browser_wheel(uint32_t handle, double dx, double dy) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded ||
        !std::isfinite(dx) || !std::isfinite(dy)) return 0;
    instance->runtime->ioDevices.mouseWheel.postData(dx, dy);
    return 1;
}
int xyo_browser_answer(uint32_t handle, const char* answer) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded || !answer ||
        instance->runtime->questionList.empty()) return 0;
    if (::strnlen(answer, 8193) > 8192) return 0;
    instance->runtime->emitAnswer(xyo::utf8ToU16(answer));
    return 1;
}
int xyo_browser_audio_count(uint32_t handle) {
    auto* instance = find(handle);
    return instance && instance->audio ? int(instance->audio->size()) : 0;
}
const xyo::browser::AudioBank::Event* xyo_browser_audio_event(uint32_t handle, int index) {
    auto* instance = find(handle);
    return instance && instance->audio && index >= 0
        ? instance->audio->event(size_t(index)) : nullptr;
}
int xyo_browser_audio_kind(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e ? e->kind : 0;
}
uint32_t xyo_browser_audio_id(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e ? e->id : 0;
}
const uint8_t* xyo_browser_audio_bytes(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e && !e->bytes.empty() ? e->bytes.data() : nullptr;
}
int xyo_browser_audio_size(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e ? int(e->bytes.size()) : 0;
}
const char* xyo_browser_audio_format(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e ? e->format.c_str() : nullptr;
}
double xyo_browser_audio_volume(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e ? e->volume : 0;
}
double xyo_browser_audio_pitch(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e ? e->pitch : 0;
}
double xyo_browser_audio_pan(uint32_t handle, int index) {
    auto* e = xyo_browser_audio_event(handle, index);
    return e ? e->pan : 0;
}
int xyo_browser_audio_consume(uint32_t handle) {
    auto* instance = find(handle);
    if (!instance || !instance->audio) return 0;
    instance->audio->consume();
    return 1;
}
int xyo_browser_audio_complete(uint32_t handle, uint32_t id) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->audio) return 0;
    instance->audio->acknowledge(id);
    return 1;
}
const char* xyo_browser_error(uint32_t handle) {
    auto* instance = find(handle);
    return instance ? instance->error.c_str() : "invalid handle";
}

const char* xyo_browser_snapshot(uint32_t handle) {
    Enter lock;
    auto* instance = find(handle);
    if (!lock.acquired || !instance || !instance->loaded) return nullptr;
    if (!instance->exactRenderer) instance->scene->sync();
    std::string json = "{\"targets\":[";
    bool firstTarget = true;
    for (auto* target : instance->runtime->targets) {
        if (!target) continue;
        if (!firstTarget) json += ",";
        firstTarget = false;
        json += "{\"id\":" + quote(target->id)
            + ",\"name\":" + quote(xyo::SStr::toUtf8(target->getName()))
            + ",\"isStage\":" + (target->isStage ? "true" : "false")
            + ",\"isOriginal\":" + (target->isOriginal ? "true" : "false")
            + ",\"drawableId\":" + std::to_string(target->drawableID)
            + ",\"layerOrder\":" + std::to_string(target->layerOrder)
            + ",\"x\":" + std::to_string(target->x)
            + ",\"y\":" + std::to_string(target->y)
            + ",\"direction\":" + std::to_string(target->direction)
            + ",\"size\":" + std::to_string(target->size)
            + ",\"visible\":" + (target->visible ? "true" : "false")
            + ",\"currentCostume\":" + std::to_string(target->currentCostume)
            + ",\"rotationStyle\":" + quote(target->rotationStyle)
            + ",\"bubbleText\":" + quote(xyo::SStr::toUtf8(target->bubbleText))
            + ",\"bubbleType\":" + quote(target->bubbleType)
            + ",\"variables\":{";
        bool firstVar = true;
        for (const auto& [id, variable] : target->variables) {
            if (variable.type != xyo::Variable::kScalarType) continue;
            if (!firstVar) json += ",";
            firstVar = false;
            json += quote(id) + ":" + quote(xyo::SStr::toUtf8(xyo::cast::toString(variable.value)));
        }
        json += "},\"lists\":{";
        bool firstList = true;
        for (const auto& [id, variable] : target->variables) {
            if (variable.type != xyo::Variable::kListType || !variable.list) continue;
            if (!firstList) json += ",";
            firstList = false;
            json += quote(id) + ":[";
            for (uint32_t i = 0; i < variable.list->len; ++i) {
                if (i) json += ",";
                json += quote(xyo::SStr::toUtf8(xyo::cast::toString(variable.list->get0(i))));
            }
            json += "]";
        }
        json += "}}";
    }
    json += "],\"pen\":" + instance->scene->consumePenJson();
    if (instance->runtime->questionList.empty()) json += ",\"question\":null}";
    else json += ",\"question\":" +
        quote(xyo::SStr::toUtf8(instance->runtime->questionList.front().question)) + "}";
    instance->snapshot = std::move(json);
    return instance->snapshot.c_str();
}

} // extern "C"
