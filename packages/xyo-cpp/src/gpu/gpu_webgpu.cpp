// xyo-cpp: WebGPU compute executor for browser wasm.
// The WebGPU API is asynchronous, while xyo_gpu_repeat is synchronous and can
// be called from JIT-generated uninstrumented wasm. We therefore run WebGPU in
// a dedicated worker and synchronize through a SharedArrayBuffer. This keeps
// the exact serial ABI without requiring Asyncify frames to cross generated
// modules. Cross-origin isolation is required by the web embedding; without
// SharedArrayBuffer the caller falls back to the CPU loop.
#include "gpu_webgpu.hpp"

#ifndef __EMSCRIPTEN__

namespace xyo::gpu {
bool webgpuExecSupported() { return false; }
bool webgpuExecParallel(ExecRequest&, Runtime*) { return false; }
} // namespace xyo::gpu

#else

#include "gpu_analysis.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>

#include "../engine/runtime.hpp"

static const char kGpuVmWgsl[] =
#include "gpu_vm_wgsl.inc"
    ;

EM_JS(int, xyo_webgpu_exec_js,
      (uintptr_t paramsPtr, int nParams,
       uintptr_t codePtr, int codeLen,
       uintptr_t globalsPtr, int nGlobals,
       int lanes, int maxPerLane, int nWb, int stride,
       uintptr_t laneOutPtr, uintptr_t countsPtr, uintptr_t recordsPtr,
       uintptr_t wgslPtr, int wgslLen), {
    function trace(msg) { if (globalThis.__xyoGpuTrace) console.log('xyo gpu js', msg); }
    if (typeof SharedArrayBuffer === 'undefined' || typeof Worker === 'undefined' ||
        typeof navigator === 'undefined' || !navigator.gpu) { trace('unsupported browser api'); return 0; }

    function align4(x) { return (x + 3) & ~3; }
    function workerMain() {
        let device = null;
        let pipeline = null;
        let deviceError = false;

        function makeInputBuffer(bytes, usage) {
            const size = Math.max(4, bytes.byteLength);
            const buffer = device.createBuffer({
                size: size,
                usage: usage | GPUBufferUsage.COPY_DST,
                mappedAtCreation: false
            });
            if (bytes.byteLength) {
                // WebGPU rejects views backed by a growable SharedArrayBuffer.
                // Copy the small dispatch inputs into an ordinary ArrayBuffer.
                const copy = new Uint8Array(bytes.byteLength);
                copy.set(bytes);
                device.queue.writeBuffer(buffer, 0, copy);
            }
            return buffer;
        }
        function makeOutputBuffer(size) {
            return device.createBuffer({
                size: Math.max(4, size),
                usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC
            });
        }
        async function readBuffer(buffer, size) {
            const staging = device.createBuffer({
                size: Math.max(4, size),
                usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ
            });
            const encoder = device.createCommandEncoder();
            encoder.copyBufferToBuffer(buffer, 0, staging, 0, size);
            device.queue.submit([encoder.finish()]);
            await staging.mapAsync(GPUMapMode.READ);
            const copy = staging.getMappedRange().slice(0);
            staging.unmap();
            staging.destroy();
            return copy;
        }
        let initPromise = null;
        function init() {
            if (!initPromise) initPromise = initInner();
            return initPromise;
        }
        async function initInner() {
            const adapter = await navigator.gpu.requestAdapter();
            if (!adapter) throw new Error('WebGPU adapter unavailable');
            device = await adapter.requestDevice();
            if (!device) throw new Error('WebGPU device unavailable');
            device.addEventListener('uncapturederror', function() { deviceError = true; });
            const module = device.createShaderModule({ code: WGSL_SOURCE });
            pipeline = await device.createComputePipelineAsync({
                layout: 'auto',
                compute: { module: module, entryPoint: 'main' }
            });
        }
        async function execute(ctrl, data) {
            await init();
            const msg = {
                lanes: ctrl[3], maxPerLane: ctrl[4], stride: ctrl[6],
                nParams: ctrl[7], codeLen: ctrl[8], nGlobals: ctrl[9],
                pOff: ctrl[10], cOff: ctrl[11], gOff: ctrl[12],
                cntOutOff: ctrl[13], loutOutOff: ctrl[14], recOutOff: ctrl[15]
            };
            const u8 = new Uint8Array(data);
            const pBytes = msg.nParams * 4;
            const cBytes = msg.codeLen * 4;
            const gBytes = Math.max(1, msg.nGlobals) * 4;
            const cntBytes = msg.lanes * 4;
            const loutBytes = msg.lanes * msg.stride * 4;
            const recBytes = msg.lanes * msg.maxPerLane * 48;
            const params = new Uint8Array(u8.buffer, msg.pOff, pBytes);
            const code = new Uint8Array(u8.buffer, msg.cOff, cBytes);
            const globals = new Uint8Array(u8.buffer, msg.gOff, gBytes);
            if (msg.lanes > 4194240) throw new Error('too many workgroups');
            if (Math.max(pBytes, cBytes, gBytes, cntBytes, loutBytes, recBytes) >
                device.limits.maxStorageBufferBindingSize)
                throw new Error('storage binding too large');

            const paramsB = makeInputBuffer(params, GPUBufferUsage.STORAGE);
            const codeB = makeInputBuffer(code, GPUBufferUsage.STORAGE);
            const globalsB = makeInputBuffer(globals, GPUBufferUsage.STORAGE);
            const recsB = makeOutputBuffer(recBytes);
            const cntsB = makeOutputBuffer(cntBytes);
            const loutB = makeOutputBuffer(loutBytes);
            const bindGroup = device.createBindGroup({
                layout: pipeline.getBindGroupLayout(0),
                entries: [
                    { binding: 0, resource: { buffer: paramsB } },
                    { binding: 1, resource: { buffer: codeB } },
                    { binding: 2, resource: { buffer: recsB } },
                    { binding: 3, resource: { buffer: cntsB } },
                    { binding: 4, resource: { buffer: loutB } },
                    { binding: 5, resource: { buffer: globalsB } }
                ]
            });
            const encoder = device.createCommandEncoder();
            const pass = encoder.beginComputePass();
            pass.setPipeline(pipeline);
            pass.setBindGroup(0, bindGroup);
            pass.dispatchWorkgroups(Math.ceil(msg.lanes / 64), 1, 1);
            pass.end();
            device.queue.submit([encoder.finish()]);

            const counts = new Uint8Array(await readBuffer(cntsB, cntBytes));
            const laneOut = new Uint8Array(await readBuffer(loutB, loutBytes));
            const records = new Uint8Array(await readBuffer(recsB, recBytes));
            new Uint8Array(u8.buffer, msg.cntOutOff, cntBytes).set(counts);
            new Uint8Array(u8.buffer, msg.loutOutOff, loutBytes).set(laneOut);
            new Uint8Array(u8.buffer, msg.recOutOff, recBytes).set(records);
            paramsB.destroy(); codeB.destroy(); globalsB.destroy();
            recsB.destroy(); cntsB.destroy(); loutB.destroy();
            if (deviceError) throw new Error('WebGPU validation error');
        }
        self.onmessage = function(ev) {
            const ctrl = new Int32Array(ev.data.ctrl);
            const data = ev.data.data;
            init().then(function() {
                Atomics.store(ctrl, 2, 1);
                Atomics.notify(ctrl, 2);
                // Atomics.wait blocks this worker's event loop, so enter it
                // only after the asynchronous WebGPU pipeline is ready.
                runLoop();
            }, function(err) {
                self.postMessage({ gpuError: String(err && err.message || err) });
                Atomics.store(ctrl, 2, -1);
                Atomics.notify(ctrl, 2);
            });
            async function runLoop() {
                let seen = 0;
                for (;;) {
                    const seq = Atomics.load(ctrl, 1);
                    if (seq === seen) {
                        Atomics.wait(ctrl, 1, seq);
                        continue;
                    }
                    seen = seq;
                    if (Atomics.load(ctrl, 0) !== 1) continue;
                    try {
                        await execute(ctrl, data);
                        Atomics.store(ctrl, 0, 2);
                    } catch (err) {
                        self.postMessage({ gpuError: String(err && err.message || err) });
                        ctrl[16] = String(err && err.message || err).length;
                        Atomics.store(ctrl, 0, -1);
                    }
                    Atomics.notify(ctrl, 0);
                }
            }
        };
    }

    function ensureWorker(shader) {
        let state = globalThis.__xyoWebgpuWorker;
        if (!state) {
            let source = workerMain.toString();
            source = 'const WGSL_SOURCE = ' + JSON.stringify(shader) + ';\n(' + source + ')();';
            const blob = new Blob([source], { type: 'text/javascript' });
            const worker = new Worker(URL.createObjectURL(blob));
            const ctrlBuffer = new SharedArrayBuffer(256);
            let data;
            try {
                data = new SharedArrayBuffer(1024 * 1024, { maxByteLength: 256 * 1024 * 1024 });
                if (!data.growable) throw new Error('fixed shared buffer');
            } catch (e) {
                data = new SharedArrayBuffer(64 * 1024 * 1024);
            }
            state = { worker: worker, ctrlBuffer: ctrlBuffer, ctrl: new Int32Array(ctrlBuffer), data: data };
            worker.onerror = function(ev) { if (typeof console !== 'undefined') console.warn('xyo WebGPU worker error', ev && ev.message); Atomics.store(state.ctrl, 2, -1); };
            worker.onmessage = function(ev) { if (ev.data && ev.data.gpuError && typeof console !== 'undefined') console.warn('xyo WebGPU', ev.data.gpuError); };
            worker.postMessage({ ctrl: ctrlBuffer, data: data });
            globalThis.__xyoWebgpuWorker = state;
        }
        return state;
    }

    const shader = new TextDecoder().decode(HEAPU8.subarray(wgslPtr, wgslPtr + wgslLen));
    const workerState = ensureWorker(shader);
    if (lanes <= 0) { trace('warmup or empty dispatch'); return 0; }
    if (Atomics.load(workerState.ctrl, 2) !== 1 && typeof document === 'undefined') {
        // The unified player executes xyo inside a DedicatedWorker, where
        // blocking is legal. Wait briefly for the nested WebGPU worker's
        // asynchronous device/pipeline initialization instead of wasting the
        // first dispatch on the CPU fallback. The browser main thread still
        // cannot block and keeps the conservative not-ready fallback.
        const initDeadline = performance.now() + 5000;
        while (Atomics.load(workerState.ctrl, 2) === 0 && performance.now() < initDeadline)
            Atomics.wait(workerState.ctrl, 2, 0, 50);
    }
    if (Atomics.load(workerState.ctrl, 2) !== 1) { trace('worker not ready'); return 0; }
    const pBytes = nParams * 4;
    const cBytes = codeLen * 4;
    const gBytes = Math.max(1, nGlobals) * 4;
    const cntBytes = lanes * 4;
    const loutBytes = lanes * stride * 4;
    const recBytes = lanes * maxPerLane * 48;
    let off = 0;
    const pOff = off; off = align4(off + pBytes);
    const cOff = off; off = align4(off + cBytes);
    const gOff = off; off = align4(off + gBytes);
    const cntOutOff = off; off = align4(off + cntBytes);
    const loutOutOff = off; off = align4(off + loutBytes);
    const recOutOff = off; off = align4(off + recBytes);
    if (off > 256 * 1024 * 1024) { trace('dispatch too large'); return 0; }

    if (workerState.data.byteLength < off) {
        if (!workerState.data.growable) { trace('shared buffer too small'); return 0; }
        try { workerState.data.grow(Math.min(256 * 1024 * 1024, align4(off + 65536))); }
        catch (e) { trace('shared buffer grow failed'); return 0; }
    }
    const data = workerState.data;
    const du8 = new Uint8Array(data);
    du8.set(HEAPU8.subarray(paramsPtr, paramsPtr + pBytes), pOff);
    du8.set(HEAPU8.subarray(codePtr, codePtr + cBytes), cOff);
    if (nGlobals) du8.set(HEAPU8.subarray(globalsPtr, globalsPtr + nGlobals * 4), gOff);
    const ctrl = workerState.ctrl;
    ctrl[3] = lanes; ctrl[4] = maxPerLane; ctrl[5] = nWb; ctrl[6] = stride;
    ctrl[7] = nParams; ctrl[8] = codeLen; ctrl[9] = nGlobals;
    ctrl[10] = pOff; ctrl[11] = cOff; ctrl[12] = gOff;
    ctrl[13] = cntOutOff; ctrl[14] = loutOutOff; ctrl[15] = recOutOff;
    Atomics.store(ctrl, 0, 1);
    const seq = Atomics.add(ctrl, 1, 1) + 1;
    Atomics.notify(ctrl, 1);

    // Atomics.wait is forbidden on the browser main thread. The unified
    // runtime normally executes in a DedicatedWorker (importScripts exists even
    // after the SDL document shim), so block there instead of busy-waiting.
    // Node workers/main threads also permit waiting; browser main-thread shell
    // callers keep the conservative bounded polling loop.
    const canWait = typeof importScripts === 'function' ||
        (typeof process !== 'undefined' && !!(process.versions && process.versions.node));
    const deadline = performance.now() + 30000;
    while (Atomics.load(ctrl, 0) === 1) {
        if (performance.now() > deadline) {
            Atomics.store(workerState.ctrl, 2, -1);
            return 0;
        }
        if (canWait) Atomics.wait(ctrl, 0, 1, 10);
    }
    const state = Atomics.load(ctrl, 0);
    if (state !== 2) { trace('worker execution failed state=' + state + ' errlen=' + ctrl[16]); return 0; }
    trace('dispatch complete lanes=' + lanes);

    HEAPU8.set(du8.subarray(cntOutOff, cntOutOff + cntBytes), countsPtr);
    HEAPU8.set(du8.subarray(loutOutOff, loutOutOff + loutBytes), laneOutPtr);
    HEAPU8.set(du8.subarray(recOutOff, recOutOff + recBytes), recordsPtr);
    return 1;
})

EM_JS(int, xyo_webgpu_api_supported, (), {
    return typeof SharedArrayBuffer !== 'undefined' && typeof Worker !== 'undefined' &&
        typeof navigator !== 'undefined' && !!navigator.gpu ? 1 : 0;
});


EM_JS(int, xyo_webgpu_ready_js, (), {
    const state = globalThis.__xyoWebgpuWorker;
    return state ? Atomics.load(state.ctrl, 2) : 0;
});

extern "C" EMSCRIPTEN_KEEPALIVE void xyo_webgpu_warmup() {
    (void)xyo_webgpu_exec_js(0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                             0, 0, 0,
                             reinterpret_cast<uintptr_t>(kGpuVmWgsl),
                             int(std::strlen(kGpuVmWgsl)));
}

extern "C" EMSCRIPTEN_KEEPALIVE int xyo_webgpu_ready() {
    return xyo_webgpu_ready_js();
}

namespace xyo::gpu {

bool webgpuExecSupported() {
    static const bool supported = xyo_webgpu_api_supported() != 0;
    return supported;
}

bool webgpuExecParallel(ExecRequest& req, Runtime* runtime) {
    req.executed = false;
    req.laneOut = nullptr;
    req.overflow = false;
    req.nRecords = 0;
    if (!req.code || req.codeLen == 0 || (req.codeLen & 1) ||
        req.codeLen > 2u * 65536u) return false;
    if (req.nSlots > 96 || req.nWb > 128) return false;
    if (!req.lanes || !req.maxPerLane || req.maxPerLane > 2048) return false;
    if (req.lanes > 4194240) return false;
    std::string validation;
    if (!validateBytecode(req.code, req.codeLen / 2, req.nSlots,
                          req.nGlobals, req.nWb, &validation))
        return false;
    if (req.nWb && !req.wbSlots) return false;
    for (uint32_t i = 0; i < req.nWb; ++i)
        if (req.wbSlots[i] >= req.nSlots) return false;
    if (req.nGlobals && !req.globals) return false;

    const uint32_t stride = laneOutStride(req.nWb);
    const uint64_t hostOutBytes = uint64_t(req.lanes) * stride * 4;
    const uint64_t recBytes = uint64_t(req.lanes) * req.maxPerLane * 48;
    if (hostOutBytes > uint64_t(512) * 1024 * 1024 ||
        recBytes > uint64_t(256) * 1024 * 1024)
        return false;

    std::vector<float> params(28 + req.nWb, 0.0f);
    params[0] = req.startX;
    params[1] = req.startY;
    params[2] = req.penSize;
    params[3] = req.penHSV[0];
    params[4] = req.penHSV[1];
    params[5] = req.penHSV[2];
    params[6] = req.penHSV[3];
    params[7] = req.penDown ? 1.0f : 0.0f;
    params[8] = req.fenceL;
    params[9] = req.fenceR;
    params[10] = req.fenceB;
    params[11] = req.fenceT;
    params[12] = float(req.nSlots);
    params[13] = float(req.nWb);
    params[14] = float(req.maxPerLane);
    params[15] = float(req.lanes);
    std::memcpy(&params[16], &req.baseSeed, 4);
    params[17] = float(req.codeLen / 2);
    params[18] = float(stride);
    params[19] = req.miscLimits ? 1.0f : 0.0f;
    for (uint32_t i = 0; i < req.nWb; ++i)
        params[20 + i] = float(req.wbSlots[i]);
    const uint32_t eb = 20 + req.nWb;
    params[eb] = req.penDownAll ? 1.0f : 0.0f;
    params[eb + 1] = float(req.endAttrMask);
    for (int k = 0; k < 5; ++k) params[eb + 2 + k] = req.endAttr[k];
    params[27 + req.nWb] = 0.0f;

    std::vector<float> laneOut(size_t(req.lanes) * stride);
    std::vector<uint32_t> counts(req.lanes);
    std::vector<float> records(size_t(req.lanes) * req.maxPerLane * 12);

    const int ok = xyo_webgpu_exec_js(
        reinterpret_cast<uintptr_t>(params.data()), int(params.size()),
        reinterpret_cast<uintptr_t>(req.code), int(req.codeLen),
        reinterpret_cast<uintptr_t>(req.globals), int(req.nGlobals),
        int(req.lanes), int(req.maxPerLane), int(req.nWb), int(stride),
        reinterpret_cast<uintptr_t>(laneOut.data()),
        reinterpret_cast<uintptr_t>(counts.data()),
        reinterpret_cast<uintptr_t>(records.data()),
        reinterpret_cast<uintptr_t>(kGpuVmWgsl),
        int(std::strlen(kGpuVmWgsl)));
    if (!ok) return false;

    uint64_t totalRecords = 0;
    bool countsOk = true;
    for (uint32_t lane = 0; lane < req.lanes; ++lane) {
        const uint32_t raw = counts[lane];
        if (raw & 0x80000000u) countsOk = false;
        const uint32_t n = raw & 0x7fffffffu;
        if (n > req.maxPerLane) countsOk = false;
        else totalRecords += n;
    }
    req.overflow = !countsOk;
    if (!countsOk) return false;

    if (runtime && runtime->renderer && totalRecords) {
        int skin = runtime->penSkinId;
        if (skin < 0) {
            skin = runtime->renderer->createPenSkin();
            runtime->penSkinId = skin;
        }
        if (skin >= 0) {
            for (uint32_t lane = 0; lane < req.lanes; ++lane) {
                const uint32_t n = counts[lane] & 0x7fffffffu;
                for (uint32_t r = 0; r < n; ++r) {
                    const size_t base = (size_t(lane) * req.maxPerLane + r) * 12;
                    const float rgba[4] = {
                        records[base + 5], records[base + 6],
                        records[base + 7], records[base + 8]
                    };
                    runtime->renderer->penLine(
                        skin, rgba, records[base + 4],
                        records[base + 0], records[base + 1],
                        records[base + 2], records[base + 3]);
                }
            }
        }
    }

    req.nRecords = uint32_t(std::min<uint64_t>(totalRecords, UINT32_MAX));
    // WGSL compute uses f32 lanes, while the backend-neutral GPU ABI exposes
    // laneOut as double. Convert after readback instead of publishing the
    // float buffer through an incompatible pointer type.
    // laneOut is consumed synchronously by xyo_gpu_repeat immediately after
    // this call. Keep the backing store alive until the next dispatch, just
    // like the GL executor's retained gpuLaneOut_ vector.
    static thread_local std::vector<double> retained;
    retained.assign(laneOut.begin(), laneOut.end());
    req.laneOut = retained.data();
    req.executed = true;
    return true;
}

} // namespace xyo::gpu

#endif
