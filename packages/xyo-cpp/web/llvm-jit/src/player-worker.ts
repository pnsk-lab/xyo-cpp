import { createLLVMWorkerClient } from './client';
import { LLVMPipeline } from './pipeline';
import { loadRuntime, loadCppCompiler, setAssetRoot } from './emscripten-modules';
import { UnifiedSB3Executor } from './unified-runtime';
import { installSdlWorkerShim } from './sdl-worker-shim';
import { WebGPUStageCompositor } from './webgpu-stage';

type Request =
  | { id: number; type: 'load'; bytes: Uint8Array; origin: string; canvas?: OffscreenCanvas; gpuTrace?: boolean; validateWebgpu?: boolean; toolWorkerUrl?: string; assetBase?: string }
  | { id: number; type: 'greenFlag' | 'step' | 'stop' | 'snapshot' }
  | { id: number; type: 'pixel'; x: number; y: number }
  | { id: number; type: 'frame' }
  | { id: number; type: 'key'; key: string; down: boolean; keyCode?: number }
  | { id: number; type: 'mouse'; x: number; y: number; down: boolean; button: number; hasDown: boolean }
  | { id: number; type: 'wheel'; dx: number; dy: number }
  | { id: number; type: 'ackAudio'; soundId: number }
  | { id: number; type: 'answer'; text: string };

let runner: UnifiedSB3Executor | undefined;
let sdlCanvas: OffscreenCanvas | undefined;
let stagePresenter: WebGPUStageCompositor | undefined;
let compiler: LLVMPipeline | undefined;
let busy = Promise.resolve();

async function presentStage(): Promise<boolean> {
  if (!stagePresenter || !runner) return false;
  const frame = runner.framePixels();
  if (!frame) return false;
  return stagePresenter.presentFrame(frame.pixels, frame.width, frame.height);
}

function frameDiagnostics() {
  const frame = runner?.framePixels();
  let frameCenter = '';
  if (frame) {
    const offset = (Math.floor(frame.height / 2) * frame.width + Math.floor(frame.width / 2)) * 4;
    frameCenter = [...frame.pixels.subarray(offset, offset + 4)].join(',');
  }
  return {
    frameSerial: frame?.serial ?? 0,
    frameWidth: frame?.width ?? 0,
    frameHeight: frame?.height ?? 0,
    frameCenter,
  };
}

const emit = (id: number, payload: Record<string, unknown>): void => {
  self.postMessage({ id, ...payload });
};

async function dispatch(request: Request): Promise<void> {
  const { id } = request;
  try {
    if (request.type === 'load') {
      if (!(request.bytes instanceof Uint8Array) || request.bytes.length > 16 * 1024 * 1024)
        throw Error('SB3 ZIP exceeds 16MiB limit');
      if (request.gpuTrace) (globalThis as Record<string, unknown>).__xyoGpuTrace = true;
      // Runtime/load already replaces the xyo Runtime and renderer inside the
      // same browser instance. Reusing the Emscripten instance also reuses its
      // SDL canvas context correctly; destroying it would leave the transferred
      // canvas unusable by the next instance.
      if (!compiler) {
        // asset のルートはホストページが注入する（ライブラリ利用時は pack 済み
        // dist 内の llvm-assets を指す）。指定がなければ origin 直下の既定パス。
        const assetBase = request.assetBase ?? '/llvm-assets/';
        if (request.assetBase) setAssetRoot(request.assetBase);
        const toolWorker = request.toolWorkerUrl ?? '/assets/tool-worker.js';
        const assetUrl = (name: string) => new URL(
          assetBase.endsWith('/') ? assetBase + name : assetBase + '/' + name, request.origin);
        const client = createLLVMWorkerClient(
          new URL(toolWorker, request.origin),
          assetUrl('llc-browser.mjs'),
          assetUrl('lld-browser.mjs'),
        );
        compiler = new LLVMPipeline(client);
      }
      if (request.canvas) {
        stagePresenter?.destroy();
        stagePresenter = undefined;
        const webgpu = await WebGPUStageCompositor.create(request.canvas, request.validateWebgpu === true);
        if (webgpu) {
          // WebGPU owns the visible composition; SDL receives a hidden canvas below.
          stagePresenter = webgpu;
        } else {
          sdlCanvas = request.canvas;
        }
      }
      if (stagePresenter && !sdlCanvas) {
        // Keep xyo's authoritative SDL renderer on a hidden canvas and let
        // WebGPU own the visible composition. Canvas2D/SDL never touches the
        // visible canvas in this mode, so its single WebGPU context remains valid.
        sdlCanvas = new OffscreenCanvas(
          Math.max(1, request.canvas?.width || 480),
          Math.max(1, request.canvas?.height || 360),
        );
      }
      if (!runner) {
        if (sdlCanvas) installSdlWorkerShim(sdlCanvas);
        const runtimeOptions: Record<string, unknown> = sdlCanvas ? { canvas: sdlCanvas } : {};
        const [runtime, cppCompiler] = await Promise.all([loadRuntime(runtimeOptions), loadCppCompiler()]);
        runner = new UnifiedSB3Executor(runtime, compiler, cppCompiler);
      }
      if (stagePresenter || request.validateWebgpu === true) runner.setFrameCapture(true);
      // GPU worker initialization is asynchronous and nested workers only
      // start once this worker yields. Give WebGPU a short event-loop window
      // before project execution can begin; unsupported/error states finish
      // immediately and CPU fallback remains exact.
      const gpuDeadline = Date.now() + 800;
      while (runner.webgpuReady() === 0 && Date.now() < gpuDeadline)
        await new Promise(resolve => setTimeout(resolve, 20));
      await runner.load(request.bytes);
      const presented = await presentStage();
      emit(id, { ok: true, type: 'loaded', mode: runner.mode, stagePresented: presented, stageError: stagePresenter?.lastError ?? '', compositionCenter: stagePresenter?.lastCompositionCenter ?? '', compositionError: stagePresenter?.lastValidationError ?? '', compositionMismatches: stagePresenter?.lastValidationMismatches ?? -1, ...frameDiagnostics(),
        backend: runner.compilerBackend, diagnostic: runner.compileDiagnostic, exactRenderer: runner.exactRenderer,
        cacheHits: runner.compileCacheHits, mlirFrontendCount: runner.mlirFrontendCount, megaOptimizedCount: runner.megaOptimizedCount,
        stagePresenter: stagePresenter ? 'webgpu' : 'sdl',
        stageWidth: runner.stageWidth, stageHeight: runner.stageHeight,
        snapshot: runner.snapshot(), audio: runner.audioEvents() });
      return;
    }
    if (!runner) throw Error('Load a project before using the player');
    switch (request.type) {
      case 'greenFlag': runner.greenFlag(); break;
      case 'step': runner.step(); break;
      case 'stop': runner.stop(); break;
      case 'snapshot': break;
      case 'pixel': break;
      case 'frame': break;
      case 'key': runner.key(request.key, request.down, request.keyCode ?? -1); break;
      case 'mouse': runner.mouse(request.x, request.y, request.down, request.button, request.hasDown); break;
      case 'wheel': runner.wheel(request.dx, request.dy); break;
      case 'ackAudio': runner.completeSound(request.soundId); break;
      case 'answer': runner.answer(request.text); break;
    }
    const presented = (request.type === 'greenFlag' || request.type === 'step' ||
        request.type === 'stop' || request.type === 'snapshot')
      ? await presentStage() : false;
    const capturedFrame = runner.framePixels();
    emit(id, { ok: true, type: request.type, stagePresented: presented, stageError: stagePresenter?.lastError ?? '', compositionCenter: stagePresenter?.lastCompositionCenter ?? '', compositionError: stagePresenter?.lastValidationError ?? '', compositionMismatches: stagePresenter?.lastValidationMismatches ?? -1, ...frameDiagnostics(),
      ...(request.type === 'pixel' ? { pixel: runner.framePixel(request.x, request.y) } : {}),
      ...(request.type === 'frame' ? { framePixels: capturedFrame ? new Uint8Array(capturedFrame.pixels) : undefined } : {}),
      ...(request.type === 'key' || request.type === 'mouse' || request.type === 'wheel' || request.type === 'ackAudio'
        ? {} : { snapshot: runner.snapshot(), audio: runner.audioEvents() }) });
  } catch (error) {
    emit(id, { ok: false, type: request.type,
      error: error instanceof Error ? error.message : String(error) });
  }
}

self.addEventListener('message', (event: MessageEvent<Request>) => {
  // Process all events in order, including key changes before a step.
  busy = busy.then(() => dispatch(event.data)).catch(error => {
    emit(event.data.id, { ok: false, error: String(error) });
  });
});
