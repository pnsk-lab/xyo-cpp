import { unzipSync } from 'fflate';
import workerUrl from './player-worker.ts?worker&url';

type Costume = { md5ext?: string; assetId?: string; dataFormat?: string; rotationCenterX?: number; rotationCenterY?: number; bitmapResolution?: number };
type Metadata = { name: string; isStage: boolean; costumes: Costume[]; variables?: Record<string, [string, unknown]> };
type Sprite = {
  name: string; isStage: boolean; drawableId: number; layerOrder: number;
  x: number; y: number; direction: number; size: number; visible: boolean;
  currentCostume: number; rotationStyle: string; bubbleText: string; variables?: Record<string,string>;
};
type Stroke = { type: 'clear' | 'line' | 'stamp'; rgba?: number[]; size?: number;
  x0?: number; y0?: number; x1?: number; y1?: number; drawableId?: number };
type Snapshot = { targets: Sprite[]; pen: Stroke[]; question?: string | null };
type AudioEvent = { kind: number; id: number; format: string; bytes: Uint8Array;
  volume: number; pitch: number; pan: number };
type Response = { id: number; ok: boolean; type: string; mode?: string; backend?: string;
  diagnostic?: string; exactRenderer?: boolean; stagePresenter?: string; cacheHits?: number; mlirFrontendCount?: number; megaOptimizedCount?: number; stageWidth?: number; stageHeight?: number; error?: string; snapshot?: Snapshot; audio?: AudioEvent[]; frameSerial?: number; frameWidth?: number; frameHeight?: number; frameCenter?: string; stagePresented?: boolean; stageError?: string; compositionCenter?: string; compositionError?: string; compositionMismatches?: number; pixel?: number[]; framePixels?: Uint8Array };

const canvas = document.querySelector<HTMLCanvasElement>('#stage')!;
const stageWrap = document.querySelector<HTMLElement>('#stage-wrap');
const file = document.querySelector<HTMLInputElement>('#project')!;
const play = document.querySelector<HTMLButtonElement>('#play')!;
const stop = document.querySelector<HTMLButtonElement>('#stop')!;
const status = document.querySelector<HTMLElement>('#player-status')!;
const frame = document.querySelector<HTMLElement>('#player-frame')!;
const askForm = document.querySelector<HTMLFormElement>('#ask-form')!;
const askQuestion = document.querySelector<HTMLElement>('#ask-question')!;
const askAnswer = document.querySelector<HTMLInputElement>('#ask-answer')!;
const variablePanel = document.querySelector<HTMLElement>('#player-vars')!;
let ctx: CanvasRenderingContext2D | null = null;
let fallbackCanvas: HTMLCanvasElement | undefined;
let exactRenderer = false;
let stageWidth = 480;
let stageHeight = 360;
let stageControl: OffscreenCanvas | undefined;
const penCanvas = document.createElement('canvas');
penCanvas.width = 480; penCanvas.height = 360;
const pen = penCanvas.getContext('2d')!;
let worker = new Worker(workerUrl, { type: 'module' });
let audioContext: AudioContext | undefined;
let audioGeneration = 0;
const audioVoices = new Map<number, AudioBufferSourceNode>();
function stopAudio() {
  ++audioGeneration;
  for (const voice of audioVoices.values()) {
    try { voice.stop(); } catch { /* already stopped */ }
  }
  audioVoices.clear();
}
function acknowledge(id: number) {
  void send({ type: 'ackAudio', soundId: id }).catch(() => {});
}
async function playSound(event: AudioEvent, generation: number) {
  try {
    if (!audioContext || !event.bytes.byteLength) { acknowledge(event.id); return; }
    const bytes = Uint8Array.from(event.bytes);
    const buffer = await audioContext.decodeAudioData(bytes.buffer);
    if (generation !== audioGeneration) { acknowledge(event.id); return; }
    const source = audioContext.createBufferSource();
    source.buffer = buffer;
    source.playbackRate.value = Math.pow(2, Math.max(-360, Math.min(360, event.pitch)) / 120);
    const gain = audioContext.createGain();
    gain.gain.value = Math.max(0, Math.min(100, event.volume)) / 100;
    const panner = audioContext.createStereoPanner();
    panner.pan.value = Math.max(-1, Math.min(1, event.pan / 100));
    source.connect(gain).connect(panner).connect(audioContext.destination);
    source.onended = () => {
      audioVoices.delete(event.id);
      acknowledge(event.id);
    };
    audioVoices.set(event.id, source);
    source.start();
  } catch {
    acknowledge(event.id);
  }
}
function processAudio(events: AudioEvent[] = []) {
  for (const event of events) {
    if (event.kind === 2) stopAudio();
    else if (event.kind === 1) void playSound(event, audioGeneration);
  }
}
let counter = 0;
let running = false;
let pendingStep = false;
let ticks = 0;
let metadata: Metadata[] = [];
const assets = new Map<string, ImageBitmap | HTMLImageElement>();
let imageUrls: string[] = [];
const pending = new Map<number, { resolve: (r: Response) => void; reject: (e: Error) => void; timeout: number }>();
const warn = (message: string) => { status.textContent = message; };

function attach() {
  worker.onmessage = (event: MessageEvent<Response>) => {
    const entry = pending.get(event.data.id);
    if (!entry) return;
    pending.delete(event.data.id);
    clearTimeout(entry.timeout);
    if (event.data.ok) { processAudio(event.data.audio); entry.resolve(event.data); }
    else entry.reject(Error(event.data.error ?? 'runtime error'));
  };
}
attach();
function reset() {
  stopAudio();
  worker.terminate();
  for (const p of pending.values()) { clearTimeout(p.timeout); p.reject(Error('worker restarted')); }
  pending.clear();
  worker = new Worker(workerUrl, { type: 'module' });
  attach();
  running = false;
}
function send(request: Record<string, unknown>, ms = 15000, transfer: Transferable[] = []): Promise<Response> {
  return new Promise((resolve, reject) => {
    const id = ++counter;
    const timeout = window.setTimeout(() => {
      reset();
      reject(Error('worker timeout'));
    }, ms);
    pending.set(id, { resolve, reject, timeout });
    worker.postMessage({ ...request, id }, transfer);
  });
}
function drawSprite(context: CanvasRenderingContext2D, sprite: Sprite) {
  const costume = metadata.find(t => t.name === sprite.name && t.isStage === sprite.isStage)?.costumes[sprite.currentCostume];
  if (!costume || !sprite.visible) return;
  const filename = costume.md5ext ?? (costume.assetId + '.' + costume.dataFormat);
  const bitmap = assets.get(filename);
  if (!bitmap || ![sprite.x, sprite.y, sprite.size, sprite.direction].every(Number.isFinite)) return;
  context.save();
  context.translate(stageWidth / 2 + sprite.x, stageHeight / 2 - sprite.y);
  if (sprite.rotationStyle === 'all around' && !sprite.isStage)
    context.rotate((90 - sprite.direction) * Math.PI / 180);
  if (sprite.rotationStyle === 'left-right' && sprite.direction < 0 && !sprite.isStage)
    context.scale(-1, 1);
  const res = costume.bitmapResolution || 1;
  const scale = sprite.size / 100 / res;
  context.scale(scale, scale);
  const w = bitmap.width, h = bitmap.height;
  context.drawImage(bitmap, -(costume.rotationCenterX ?? w / 2), -(costume.rotationCenterY ?? h / 2));
  context.restore();
}
function fallbackTarget(): HTMLCanvasElement {
  // Once the visible canvas has been transferred to the SDL worker it can
  // never provide a 2D context again. Overlay a normal canvas in the same
  // layout box; pointer-events:none keeps hit-testing on the original stage.
  if (!stageControl) return canvas;
  if (!fallbackCanvas) {
    fallbackCanvas = document.createElement('canvas');
    fallbackCanvas.id = 'stage-fallback';
    canvas.parentElement?.appendChild(fallbackCanvas);
  }
  fallbackCanvas.width = stageWidth;
  fallbackCanvas.height = stageHeight;
  return fallbackCanvas;
}
function render(snapshot: Snapshot) {
  if (fallbackCanvas) fallbackCanvas.hidden = exactRenderer;
  const output = exactRenderer ? canvas : fallbackTarget();
  if (!exactRenderer && !ctx) ctx = output.getContext('2d');
  const wasHidden = askForm.hidden;
  askForm.hidden = snapshot.question === undefined || snapshot.question === null;
  if (!askForm.hidden) {
    askQuestion.textContent = snapshot.question ?? '';
    if (wasHidden) { askAnswer.value = ''; askAnswer.focus(); }
  }
  const ordered = [...snapshot.targets].sort((a, b) => a.layerOrder - b.layerOrder || a.drawableId - b.drawableId);
  if (!exactRenderer) {
  for (const event of snapshot.pen ?? []) {
    if (event.type === 'clear') pen.clearRect(0, 0, stageWidth, stageHeight);
    else if (event.type === 'stamp') {
      const sprite = snapshot.targets.find(t => t.drawableId === event.drawableId);
      if (sprite) drawSprite(pen, sprite);
    } else if (event.type === 'line') {
      const rgba = event.rgba ?? [0, 0, 0, 1];
      const xy = [event.x0, event.y0, event.x1, event.y1, event.size];
      if (![...rgba, ...xy].every(x => typeof x === 'number' && Number.isFinite(x))) continue;
      const color = rgba.map(x => Math.max(0, Math.min(1, x)));
      pen.strokeStyle = `rgba(${Math.round(color[0] * 255)},${Math.round(color[1] * 255)},${Math.round(color[2] * 255)},${color[3]})`;
      pen.fillStyle = pen.strokeStyle;
      pen.lineWidth = Math.max(0.1, event.size ?? 1);
      pen.lineCap = 'round';
      pen.beginPath();
      pen.moveTo(stageWidth / 2 + event.x0!, stageHeight / 2 - event.y0!);
      pen.lineTo(stageWidth / 2 + event.x1!, stageHeight / 2 - event.y1!);
      pen.stroke();
      if (event.x0 === event.x1 && event.y0 === event.y1) {
        pen.beginPath();
        pen.arc(stageWidth / 2 + event.x0!, stageHeight / 2 - event.y0!, Math.max(0.05, (event.size ?? 1) / 2), 0, Math.PI * 2);
        pen.fill();
      }
    }
  }
  ctx!.fillStyle = '#fff'; ctx!.fillRect(0, 0, stageWidth, stageHeight);
  for (const sprite of ordered) if (sprite.isStage) drawSprite(ctx!, sprite);
  ctx!.drawImage(penCanvas, 0, 0);
  for (const sprite of ordered) if (!sprite.isStage) drawSprite(ctx!, sprite);
  for (const sprite of ordered) {
    if (!sprite.visible || !sprite.bubbleText) continue;
    const text = sprite.bubbleText.slice(0, 90);
    ctx!.font = '13px system-ui';
    const width = Math.min(260, ctx!.measureText(text).width + 24);
    const x = Math.max(0, Math.min(stageWidth - width, stageWidth / 2 + 20 + sprite.x));
    const y = Math.max(22, Math.min(stageHeight - 18, stageHeight / 2 - 50 - sprite.y));
    ctx!.fillStyle = '#fff'; ctx!.strokeStyle = '#b6b6b6'; ctx!.lineWidth = 1;
    ctx!.beginPath(); ctx!.roundRect(x, y - 18, width, 27, 10); ctx!.fill(); ctx!.stroke();
    ctx!.fillStyle = '#222'; ctx!.fillText(text, x + 10, y, width - 16);
  }
  }
  const variables: string[] = [];
  for (const target of snapshot.targets) {
    if (!target.variables || !target.isStage && !target.name) continue;
    const names = metadata.find(t => t.name === target.name)?.variables ?? {};
    for (const [id, value] of Object.entries(target.variables))
      variables.push(`${target.name || 'Stage'} / ${names[id]?.[0] ?? id}: ${value}`);
  }
  variablePanel.textContent = variables.slice(0, 50).join('  |  ');
  frame.textContent = `フレーム ${ticks} / ターゲット ${ordered.length}`;
}

async function readProject(upload: File): Promise<Uint8Array> {
  if (upload.size > 16 * 1024 * 1024) throw Error('SB3 must be under 16 MiB');
  const bytes = new Uint8Array(await upload.arrayBuffer());
  let total = 0;
  const zip = unzipSync(bytes, { filter: entry => {
    total += entry.originalSize;
    if (entry.originalSize > 16 * 1024 * 1024 || total > 64 * 1024 * 1024) throw Error('ZIP exceeds size limit');
    return true;
  } });
  if (!zip['project.json']) throw Error('project.json missing');
  const project = JSON.parse(new TextDecoder().decode(zip['project.json'])) as { targets: Metadata[] };
  if (!Array.isArray(project.targets)) throw Error('invalid target list');
  metadata = project.targets;
  for (const entry of assets.values()) if (entry instanceof ImageBitmap) entry.close();
  for (const url of imageUrls) URL.revokeObjectURL(url);
  imageUrls = []; assets.clear();
  await Promise.all(metadata.flatMap(t => (t.costumes ?? []).map(async c => {
    const filename = c.md5ext ?? (c.assetId + '.' + c.dataFormat);
    const data = zip[filename];
    const ext = filename?.split('.').pop()?.toLowerCase();
    if (!data || !['png', 'jpg', 'jpeg', 'svg'].includes(ext ?? '')) return;
    const mime = ext === 'svg' ? 'image/svg+xml' : ext === 'png' ? 'image/png' : 'image/jpeg';
    try {
      const image = await createImageBitmap(new Blob([Uint8Array.from(data)], { type: mime }));
      assets.set(filename, image);
    } catch {
      // SVG is not consistently supported by createImageBitmap in browsers.
      const url = URL.createObjectURL(new Blob([Uint8Array.from(data)], { type: mime }));
      imageUrls.push(url);
      const image = new Image();
      image.src = url;
      await image.decode().catch(() => {});
      if (image.naturalWidth) assets.set(filename, image);
    }
  })));
  pen.clearRect(0, 0, stageWidth, stageHeight);
  ticks = 0;
  return bytes;
}

// Browser E2E probes use the worker-authoritative SDL capture rather than
// screenshots because headless WebGPU canvas presentation is platform-dependent.
(window as unknown as Record<string, unknown>).__xyoPlayerProbePixel =
  (x: number, y: number) => send({ type: 'pixel', x, y }).then(response => response.pixel);
(window as unknown as Record<string, unknown>).__xyoPlayerProbeFrame =
  () => send({ type: 'frame' }).then(response => response.framePixels);

play.addEventListener('click', async () => {
  if (!file.files?.[0]) { warn('SB3を選択してください'); return; }
  play.disabled = true;
  // Must unlock AudioContext synchronously in response to a user gesture.
  audioContext ??= new AudioContext();
  void audioContext.resume();
  stopAudio();
  warn('xyo-cppのプロジェクトを読み込み中…');
  try {
    const bytes = await readProject(file.files[0]);
    let transfer: Transferable[] = [];
    if (!stageControl && typeof canvas.transferControlToOffscreen === 'function') {
      stageControl = canvas.transferControlToOffscreen();
      transfer = [stageControl];
    }
    const params = new URLSearchParams(location.search);
    const gpuTrace = params.get('gpuTrace') === '1';
    const validateWebgpu = params.get('validateWebgpu') === '1';
    const loaded = await send({ type: 'load', bytes, origin: location.origin, gpuTrace, validateWebgpu,
      ...(transfer.length ? { canvas: stageControl } : {}) }, 120000, transfer);
    exactRenderer = loaded.exactRenderer === true;
    canvas.dataset.cacheHits = String(loaded.cacheHits ?? 0);
    canvas.dataset.mlirFrontendCount = String(loaded.mlirFrontendCount ?? 0);
    canvas.dataset.megaOptimizedCount = String(loaded.megaOptimizedCount ?? 0);
    canvas.dataset.frameSerial = String(loaded.frameSerial ?? 0);
    canvas.dataset.frameSize = `${loaded.frameWidth ?? 0}x${loaded.frameHeight ?? 0}`;
    canvas.dataset.stagePresented = String(loaded.stagePresented === true);
    canvas.dataset.stageError = loaded.stageError ?? '';
    canvas.dataset.compositionCenter = loaded.compositionCenter ?? '';
    canvas.dataset.compositionError = loaded.compositionError ?? '';
    canvas.dataset.compositionMismatches = String(loaded.compositionMismatches ?? -1);
    stageWidth = loaded.stageWidth && loaded.stageWidth > 0 ? loaded.stageWidth : 480;
    stageHeight = loaded.stageHeight && loaded.stageHeight > 0 ? loaded.stageHeight : 360;
    penCanvas.width = stageWidth;
    penCanvas.height = stageHeight;
    pen.clearRect(0, 0, stageWidth, stageHeight);
    if (fallbackCanvas) {
      fallbackCanvas.width = stageWidth;
      fallbackCanvas.height = stageHeight;
    }
    if (stageWrap) stageWrap.style.aspectRatio = `${stageWidth} / ${stageHeight}`;
    ctx = null;
    if (loaded.snapshot) render(loaded.snapshot);
    const started = await send({ type: 'greenFlag' });
    if (started.snapshot) render(started.snapshot);
    running = true;
    stop.disabled = false;
    warn((loaded.mode === 'llvm'
      ? `LLVM JIT: ${loaded.backend}`
      : 'インタプリタで実行中' + (loaded.diagnostic ? `（${loaded.diagnostic}）` : ''))
      + (exactRenderer ? (loaded.stagePresenter === 'webgpu' ? ' / SDL renderer + WebGPU stage' : ' / SDL renderer') : ''));
    canvas.focus();
  } catch (error) { running = false; warn('エラー: ' + String(error)); }
  finally { play.disabled = false; }
});
stop.addEventListener('click', async () => {
  running = false; stop.disabled = true;
  stopAudio();
  try {
    const r = await send({ type: 'stop' });
    if (r.snapshot) render(r.snapshot);
    warn('停止');
  } catch (error) { warn(String(error)); }
});
file.addEventListener('change', () => { running = false; stop.disabled = true; });
window.setInterval(async () => {
  if (!running || pendingStep) return;
  pendingStep = true;
  try {
    const r = await send({ type: 'step' });
    ticks++;
    if (r.snapshot) render(r.snapshot);
    canvas.dataset.frameSerial = String(r.frameSerial ?? 0);
    canvas.dataset.frameSize = `${r.frameWidth ?? 0}x${r.frameHeight ?? 0}`;
    canvas.dataset.stagePresented = String(r.stagePresented === true);
    canvas.dataset.stageError = r.stageError ?? '';
    canvas.dataset.compositionCenter = r.compositionCenter ?? '';
    canvas.dataset.compositionError = r.compositionError ?? '';
    canvas.dataset.compositionMismatches = String(r.compositionMismatches ?? -1);
    canvas.dataset.frameCenter = r.frameCenter ?? '';
  } catch (error) { running = false; warn('実行エラー: ' + String(error)); }
  finally { pendingStep = false; }
}, 1000 / 30);

function input(message: Record<string, unknown>) {
  if (running) void send(message).catch(error => {
    running = false; warn('入力エラー: ' + String(error));
  });
}
function point(event: PointerEvent) {
  const bounds = canvas.getBoundingClientRect();
  return { x: (event.clientX - bounds.left) / bounds.width * stageWidth,
    y: (event.clientY - bounds.top) / bounds.height * stageHeight };
}
canvas.addEventListener('pointerdown', event => {
  canvas.setPointerCapture(event.pointerId);
  input({ type: 'mouse', ...point(event), down: true, button: event.button, hasDown: true });
});
canvas.addEventListener('pointerup', event => {
  input({ type: 'mouse', ...point(event), down: false, button: event.button, hasDown: true });
});
canvas.addEventListener('pointermove', event => {
  input({ type: 'mouse', ...point(event), down: (event.buttons & 1) !== 0, button: 0, hasDown: false });
});
canvas.addEventListener('wheel', event => {
  event.preventDefault();
  input({ type: 'wheel', dx: event.deltaX, dy: event.deltaY });
}, { passive: false });
const browserKey = (key: string) => key === 'Space' ? ' ' : key;
const browserKeyCode = (event: KeyboardEvent) => {
  if (event.keyCode) return event.keyCode;
  if (/^Key[A-Z]$/.test(event.code)) return event.code.charCodeAt(3);
  if (/^Digit[0-9]$/.test(event.code)) return event.code.charCodeAt(5);
  if (event.code === 'Space') return 32;
  if (event.code === 'ArrowLeft') return 37;
  if (event.code === 'ArrowUp') return 38;
  if (event.code === 'ArrowRight') return 39;
  if (event.code === 'ArrowDown') return 40;
  if (event.code === 'Enter') return 13;
  return -1;
};
const captureKey = (event: KeyboardEvent) => {
  // Shift を先に離すと keydown/keyup の文字だけが変わる。ラテン大文字
  // だけでなくトルコ語配列の "İ"→"i" でも physical key は同じなので、
  // capture bookkeeping は文字ではなく code/keyCode の物理 identity を使う。
  if (event.code) return `code:${event.code}`;
  const keyCode = browserKeyCode(event);
  if (keyCode >= 0) return `keycode:${keyCode}`;
  const normalized = browserKey(event.key);
  return `key:${normalized.length === 1 ? normalized.toLowerCase() : normalized}`;
};
const interactiveTarget = (target: EventTarget | null) =>
  target instanceof HTMLElement &&
  (target.closest('button,input,textarea,select') !== null || target.isContentEditable);
const pressedKeys = new Map<string, string>();
window.addEventListener('keydown', event => {
  // Native button activation also uses Space/Enter. Leaving preventDefault()
  // active for those controls makes the player chrome itself inaccessible
  // from the keyboard, so only the stage/canvas path is captured here.
  if (interactiveTarget(event.target)) return;
  if (event.key === ' ' || event.key === 'Space' || event.key.startsWith('Arrow')) event.preventDefault();
  pressedKeys.set(captureKey(event), browserKey(event.key));
  input({ type: 'key', key: browserKey(event.key), down: true, keyCode: browserKeyCode(event) });
});
window.addEventListener('keyup', event => {
  // Focus may move from the stage to a button between down and up (for
  // example Shift+Tab). Release events belong to the key capture started on
  // the stage even when the focused control would otherwise own them.
  // dead key では keyup 側だけ "Dead" になることがあり、runtime はその
  // 文字を無視する。押下時に実際に登録した key で解放しないと押下状態が
  // 残るため、capture した元の key を送る。
  const capture = captureKey(event);
  const pressed = pressedKeys.get(capture);
  if (pressed !== undefined && pressedKeys.delete(capture))
    input({ type: 'key', key: pressed, down: false, keyCode: browserKeyCode(event) });
});
window.addEventListener('blur', () => {
  for (const key of pressedKeys.values()) input({ type: 'key', key, down: false, keyCode: -1 });
  pressedKeys.clear();
});

askForm.addEventListener('submit', event => {
  event.preventDefault();
  if (!running) return;
  const text = askAnswer.value;
  void send({ type: 'answer', text }).then(() => {
    askForm.hidden = true;
    canvas.focus();
  }).catch(error => warn('回答送信エラー: ' + String(error)));
});
