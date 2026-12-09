// DOM 非依存の xyo ブラウザプレイヤー。canvas とコールバックだけを受け取り、
// worker 通信・SDL/WebGPU 描画・音声・入力 forward・step ループを内包する。
// ライブラリ (lib.ts) とアプリ UI (player-ui.ts) の両方から使われるため、
// vite 専用の import（?worker&url 等）はここには書かない。worker と asset の
// URL は呼び出し側が必ず注入する。
import { unzipSync } from 'fflate';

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

export interface XyoPlayerOptions {
  canvas: HTMLCanvasElement;
  /** player worker の URL。アプリでは vite の worker 出力、ライブラリでは
   *  pack された player-worker.js への URL を渡す。createWorker 指定時は不要。 */
  workerUrl?: string | URL;
  /** worker を生成するファクトリ。ライブラリでは canonical な
   *  `new Worker(new URL('./player-worker.js', import.meta.url))` 形で渡し、
   *  消費側バンドラが worker を静的に検出できるようにする。 */
  createWorker?: () => Worker;
  /** tool worker（llc/lld 呼び出し用）の URL。load メッセージ経由で worker へ送る。 */
  toolWorkerUrl?: string | URL;
  /** llvm-assets（wasm 群）のルート。既定は origin 直下の /llvm-assets/。 */
  assetBase?: string;
  onStatus?: (message: string) => void;
  onVariables?: (text: string) => void;
  onFrame?: (text: string) => void;
  onAsk?: (question: string | null) => void;
  gpuTrace?: boolean;
  validateWebgpu?: boolean;
}

export class XyoPlayer {
  private readonly canvas: HTMLCanvasElement;
  private readonly workerUrl?: string | URL;
  private readonly toolWorkerUrl?: string | URL;
  private readonly assetBase?: string;
  private readonly hooks: XyoPlayerOptions;
  private ctx: CanvasRenderingContext2D | null = null;
  private fallbackCanvas: HTMLCanvasElement | undefined;
  private exactRenderer = false;
  private stageWidth = 480;
  private stageHeight = 360;
  private stageControl: OffscreenCanvas | undefined;
  private readonly penCanvas = document.createElement('canvas');
  private readonly pen: CanvasRenderingContext2D;
  private worker: Worker;
  private audioContext: AudioContext | undefined;
  private audioGeneration = 0;
  private readonly audioVoices = new Map<number, AudioBufferSourceNode>();
  private counter = 0;
  running = false;
  private pendingStep = false;
  private ticks = 0;
  private metadata: Metadata[] = [];
  private readonly assets = new Map<string, ImageBitmap | HTMLImageElement>();
  private imageUrls: string[] = [];
  private readonly pending = new Map<number, { resolve: (r: Response) => void; reject: (e: Error) => void; timeout: number }>();
  private readonly pressedKeys = new Map<string, string>();
  private stepTimer = 0;
  private readonly disposers: Array<() => void> = [];
  private destroyed = false;

  constructor(options: XyoPlayerOptions) {
    this.canvas = options.canvas;
    this.workerUrl = options.workerUrl;
    this.toolWorkerUrl = options.toolWorkerUrl;
    this.assetBase = options.assetBase;
    this.hooks = options;
    this.penCanvas.width = 480;
    this.penCanvas.height = 360;
    this.pen = this.penCanvas.getContext('2d')!;
    this.worker = this.makeWorker();
    this.attach();
    this.installInput();
  }

  private status(message: string) { this.hooks.onStatus?.(message); }

  private stopAudio() {
    ++this.audioGeneration;
    for (const voice of this.audioVoices.values()) {
      try { voice.stop(); } catch { /* already stopped */ }
    }
    this.audioVoices.clear();
  }
  private acknowledge(id: number) {
    void this.send({ type: 'ackAudio', soundId: id }).catch(() => {});
  }
  private async playSound(event: AudioEvent, generation: number) {
    try {
      if (!this.audioContext || !event.bytes.byteLength) { this.acknowledge(event.id); return; }
      const bytes = Uint8Array.from(event.bytes);
      const buffer = await this.audioContext.decodeAudioData(bytes.buffer);
      if (generation !== this.audioGeneration) { this.acknowledge(event.id); return; }
      const source = this.audioContext.createBufferSource();
      source.buffer = buffer;
      source.playbackRate.value = Math.pow(2, Math.max(-360, Math.min(360, event.pitch)) / 120);
      const gain = this.audioContext.createGain();
      gain.gain.value = Math.max(0, Math.min(100, event.volume)) / 100;
      const panner = this.audioContext.createStereoPanner();
      panner.pan.value = Math.max(-1, Math.min(1, event.pan / 100));
      source.connect(gain).connect(panner).connect(this.audioContext.destination);
      source.onended = () => {
        this.audioVoices.delete(event.id);
        this.acknowledge(event.id);
      };
      this.audioVoices.set(event.id, source);
      source.start();
    } catch {
      this.acknowledge(event.id);
    }
  }
  private processAudio(events: AudioEvent[] = []) {
    for (const event of events) {
      if (event.kind === 2) this.stopAudio();
      else if (event.kind === 1) void this.playSound(event, this.audioGeneration);
    }
  }

  private attach() {
    this.worker.onmessage = (event: MessageEvent<Response>) => {
      const entry = this.pending.get(event.data.id);
      if (!entry) return;
      this.pending.delete(event.data.id);
      clearTimeout(entry.timeout);
      if (event.data.ok) { this.processAudio(event.data.audio); entry.resolve(event.data); }
      else entry.reject(Error(event.data.error ?? 'runtime error'));
    };
  }
  private makeWorker(): Worker {
    if (this.hooks.createWorker) return this.hooks.createWorker();
    if (!this.workerUrl) throw Error('workerUrl or createWorker is required');
    return new Worker(this.workerUrl, { type: 'module' });
  }
  private reset() {
    this.stopAudio();
    this.worker.terminate();
    for (const p of this.pending.values()) { clearTimeout(p.timeout); p.reject(Error('worker restarted')); }
    this.pending.clear();
    this.worker = this.makeWorker();
    this.attach();
    this.running = false;
  }
  private send(request: Record<string, unknown>, ms = 15000, transfer: Transferable[] = []): Promise<Response> {
    return new Promise((resolve, reject) => {
      const id = ++this.counter;
      const timeout = window.setTimeout(() => {
        this.reset();
        reject(Error('worker timeout'));
      }, ms);
      this.pending.set(id, { resolve, reject, timeout });
      this.worker.postMessage({ ...request, id }, transfer);
    });
  }

  private drawSprite(context: CanvasRenderingContext2D, sprite: Sprite) {
    const costume = this.metadata.find(t => t.name === sprite.name && t.isStage === sprite.isStage)?.costumes[sprite.currentCostume];
    if (!costume || !sprite.visible) return;
    const filename = costume.md5ext ?? (costume.assetId + '.' + costume.dataFormat);
    const bitmap = this.assets.get(filename);
    if (!bitmap || ![sprite.x, sprite.y, sprite.size, sprite.direction].every(Number.isFinite)) return;
    context.save();
    context.translate(this.stageWidth / 2 + sprite.x, this.stageHeight / 2 - sprite.y);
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
  private fallbackTarget(): HTMLCanvasElement {
    // Once the visible canvas has been transferred to the SDL worker it can
    // never provide a 2D context again. Overlay a normal canvas in the same
    // layout box; pointer-events:none keeps hit-testing on the original stage.
    if (!this.stageControl) return this.canvas;
    if (!this.fallbackCanvas) {
      this.fallbackCanvas = document.createElement('canvas');
      this.fallbackCanvas.id = 'stage-fallback';
      this.canvas.parentElement?.appendChild(this.fallbackCanvas);
    }
    this.fallbackCanvas.width = this.stageWidth;
    this.fallbackCanvas.height = this.stageHeight;
    return this.fallbackCanvas;
  }
  private render(snapshot: Snapshot) {
    const { canvas } = this;
    if (this.fallbackCanvas) this.fallbackCanvas.hidden = this.exactRenderer;
    const output = this.exactRenderer ? canvas : this.fallbackTarget();
    if (!this.exactRenderer && !this.ctx) this.ctx = output.getContext('2d');
    this.hooks.onAsk?.(snapshot.question ?? null);
    const ordered = [...snapshot.targets].sort((a, b) => a.layerOrder - b.layerOrder || a.drawableId - b.drawableId);
    if (!this.exactRenderer) {
      const pen = this.pen;
      for (const event of snapshot.pen ?? []) {
        if (event.type === 'clear') pen.clearRect(0, 0, this.stageWidth, this.stageHeight);
        else if (event.type === 'stamp') {
          const sprite = snapshot.targets.find(t => t.drawableId === event.drawableId);
          if (sprite) this.drawSprite(pen, sprite);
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
          pen.moveTo(this.stageWidth / 2 + event.x0!, this.stageHeight / 2 - event.y0!);
          pen.lineTo(this.stageWidth / 2 + event.x1!, this.stageHeight / 2 - event.y1!);
          pen.stroke();
          if (event.x0 === event.x1 && event.y0 === event.y1) {
            pen.beginPath();
            pen.arc(this.stageWidth / 2 + event.x0!, this.stageHeight / 2 - event.y0!, Math.max(0.05, (event.size ?? 1) / 2), 0, Math.PI * 2);
            pen.fill();
          }
        }
      }
      const ctx = this.ctx!;
      ctx.fillStyle = '#fff'; ctx.fillRect(0, 0, this.stageWidth, this.stageHeight);
      for (const sprite of ordered) if (sprite.isStage) this.drawSprite(ctx, sprite);
      ctx.drawImage(this.penCanvas, 0, 0);
      for (const sprite of ordered) if (!sprite.isStage) this.drawSprite(ctx, sprite);
      for (const sprite of ordered) {
        if (!sprite.visible || !sprite.bubbleText) continue;
        const text = sprite.bubbleText.slice(0, 90);
        ctx.font = '13px system-ui';
        const width = Math.min(260, ctx.measureText(text).width + 24);
        const x = Math.max(0, Math.min(this.stageWidth - width, this.stageWidth / 2 + 20 + sprite.x));
        const y = Math.max(22, Math.min(this.stageHeight - 18, this.stageHeight / 2 - 50 - sprite.y));
        ctx.fillStyle = '#fff'; ctx.strokeStyle = '#b6b6b6'; ctx.lineWidth = 1;
        ctx.beginPath(); ctx.roundRect(x, y - 18, width, 27, 10); ctx.fill(); ctx.stroke();
        ctx.fillStyle = '#222'; ctx.fillText(text, x + 10, y, width - 16);
      }
    }
    const variables: string[] = [];
    for (const target of snapshot.targets) {
      if (!target.variables || !target.isStage && !target.name) continue;
      const names = this.metadata.find(t => t.name === target.name)?.variables ?? {};
      for (const [id, value] of Object.entries(target.variables))
        variables.push(`${target.name || 'Stage'} / ${names[id]?.[0] ?? id}: ${value}`);
    }
    this.hooks.onVariables?.(variables.slice(0, 50).join('  |  '));
    this.hooks.onFrame?.(`フレーム ${this.ticks} / ターゲット ${ordered.length}`);
  }

  private async readProject(bytes: Uint8Array): Promise<void> {
    let total = 0;
    const zip = unzipSync(bytes, { filter: entry => {
      total += entry.originalSize;
      if (entry.originalSize > 16 * 1024 * 1024 || total > 64 * 1024 * 1024) throw Error('ZIP exceeds size limit');
      return true;
    } });
    if (!zip['project.json']) throw Error('project.json missing');
    const project = JSON.parse(new TextDecoder().decode(zip['project.json'])) as { targets: Metadata[] };
    if (!Array.isArray(project.targets)) throw Error('invalid target list');
    this.metadata = project.targets;
    for (const entry of this.assets.values()) if (entry instanceof ImageBitmap) entry.close();
    for (const url of this.imageUrls) URL.revokeObjectURL(url);
    this.imageUrls = []; this.assets.clear();
    await Promise.all(this.metadata.flatMap(t => (t.costumes ?? []).map(async c => {
      const filename = c.md5ext ?? (c.assetId + '.' + c.dataFormat);
      const data = zip[filename];
      const ext = filename?.split('.').pop()?.toLowerCase();
      if (!data || !['png', 'jpg', 'jpeg', 'svg'].includes(ext ?? '')) return;
      const mime = ext === 'svg' ? 'image/svg+xml' : ext === 'png' ? 'image/png' : 'image/jpeg';
      try {
        const image = await createImageBitmap(new Blob([Uint8Array.from(data)], { type: mime }));
        this.assets.set(filename, image);
      } catch {
        // SVG is not consistently supported by createImageBitmap in browsers.
        const url = URL.createObjectURL(new Blob([Uint8Array.from(data)], { type: mime }));
        this.imageUrls.push(url);
        const image = new Image();
        image.src = url;
        await image.decode().catch(() => {});
        if (image.naturalWidth) this.assets.set(filename, image);
      }
    })));
    this.pen.clearRect(0, 0, this.stageWidth, this.stageHeight);
    this.ticks = 0;
  }

  /** sb3 の bytes を読み込み、worker へ転送する。音声の自動再生制限がある
   *  ため、ユーザー操作のハンドラから呼ぶこと。 */
  async load(bytes: Uint8Array): Promise<void> {
    if (bytes.length > 16 * 1024 * 1024) throw Error('SB3 must be under 16 MiB');
    // Must unlock AudioContext synchronously in response to a user gesture.
    this.audioContext ??= new AudioContext();
    void this.audioContext.resume();
    this.stopAudio();
    await this.readProject(bytes);
    const { canvas } = this;
    let transfer: Transferable[] = [];
    if (!this.stageControl && typeof canvas.transferControlToOffscreen === 'function') {
      this.stageControl = canvas.transferControlToOffscreen();
      transfer = [this.stageControl];
    }
    const loaded = await this.send({
      type: 'load', bytes, origin: location.origin,
      gpuTrace: this.hooks.gpuTrace === true,
      validateWebgpu: this.hooks.validateWebgpu === true,
      ...(this.toolWorkerUrl ? { toolWorkerUrl: String(this.toolWorkerUrl) } : {}),
      ...(this.assetBase ? { assetBase: this.assetBase } : {}),
      ...(transfer.length ? { canvas: this.stageControl } : {}),
    }, 120000, transfer);
    this.exactRenderer = loaded.exactRenderer === true;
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
    this.stageWidth = loaded.stageWidth && loaded.stageWidth > 0 ? loaded.stageWidth : 480;
    this.stageHeight = loaded.stageHeight && loaded.stageHeight > 0 ? loaded.stageHeight : 360;
    this.penCanvas.width = this.stageWidth;
    this.penCanvas.height = this.stageHeight;
    this.pen.clearRect(0, 0, this.stageWidth, this.stageHeight);
    if (this.fallbackCanvas) {
      this.fallbackCanvas.width = this.stageWidth;
      this.fallbackCanvas.height = this.stageHeight;
    }
    canvas.parentElement?.style.setProperty('aspect-ratio', `${this.stageWidth} / ${this.stageHeight}`);
    this.ctx = null;
    if (loaded.snapshot) this.render(loaded.snapshot);
    this.lastMode = loaded.mode === 'llvm'
      ? `LLVM JIT: ${loaded.backend}`
      : 'インタプリタで実行中' + (loaded.diagnostic ? `（${loaded.diagnostic}）` : '');
    if (this.exactRenderer)
      this.lastMode += loaded.stagePresenter === 'webgpu' ? ' / SDL renderer + WebGPU stage' : ' / SDL renderer';
  }

  private lastMode = '';
  get mode() { return this.lastMode; }

  async greenFlag(): Promise<void> {
    const started = await this.send({ type: 'greenFlag' });
    if (started.snapshot) this.render(started.snapshot);
    this.running = true;
    this.canvas.focus();
  }

  async stop(): Promise<void> {
    this.running = false;
    this.stopAudio();
    const r = await this.send({ type: 'stop' });
    if (r.snapshot) this.render(r.snapshot);
  }

  async answer(text: string): Promise<void> {
    if (!this.running) return;
    await this.send({ type: 'answer', text });
    this.hooks.onAsk?.(null);
    this.canvas.focus();
  }

  probePixel(x: number, y: number) {
    return this.send({ type: 'pixel', x, y }).then(response => response.pixel);
  }
  probeFrame() {
    return this.send({ type: 'frame' }).then(response => response.framePixels);
  }

  /** 30fps の step ループを開始する。destroy まで走り続ける。 */
  startLoop() {
    if (this.stepTimer) return;
    this.stepTimer = window.setInterval(async () => {
      if (!this.running || this.pendingStep) return;
      this.pendingStep = true;
      try {
        const r = await this.send({ type: 'step' });
        this.ticks++;
        if (r.snapshot) this.render(r.snapshot);
        const { canvas } = this;
        canvas.dataset.frameSerial = String(r.frameSerial ?? 0);
        canvas.dataset.frameSize = `${r.frameWidth ?? 0}x${r.frameHeight ?? 0}`;
        canvas.dataset.stagePresented = String(r.stagePresented === true);
        canvas.dataset.stageError = r.stageError ?? '';
        canvas.dataset.compositionCenter = r.compositionCenter ?? '';
        canvas.dataset.compositionError = r.compositionError ?? '';
        canvas.dataset.compositionMismatches = String(r.compositionMismatches ?? -1);
        canvas.dataset.frameCenter = r.frameCenter ?? '';
      } catch (error) {
        this.running = false;
        this.status('実行エラー: ' + String(error));
      } finally { this.pendingStep = false; }
    }, 1000 / 30);
  }

  private input(message: Record<string, unknown>) {
    if (this.running) void this.send(message).catch(error => {
      this.running = false;
      this.status('入力エラー: ' + String(error));
    });
  }
  private point(event: PointerEvent) {
    const bounds = this.canvas.getBoundingClientRect();
    return { x: (event.clientX - bounds.left) / bounds.width * this.stageWidth,
      y: (event.clientY - bounds.top) / bounds.height * this.stageHeight };
  }

  private on<K extends keyof HTMLElementEventMap>(target: HTMLElement, type: K, listener: (event: HTMLElementEventMap[K]) => void, options?: AddEventListenerOptions) {
    target.addEventListener(type, listener as EventListener, options);
    this.disposers.push(() => target.removeEventListener(type, listener as EventListener, options));
  }
  private onWindow<K extends keyof WindowEventMap>(type: K, listener: (event: WindowEventMap[K]) => void) {
    window.addEventListener(type, listener as EventListener);
    this.disposers.push(() => window.removeEventListener(type, listener as EventListener));
  }

  private installInput() {
    const { canvas } = this;
    this.on(canvas, 'pointerdown', event => {
      canvas.setPointerCapture(event.pointerId);
      this.input({ type: 'mouse', ...this.point(event), down: true, button: event.button, hasDown: true });
    });
    this.on(canvas, 'pointerup', event => {
      this.input({ type: 'mouse', ...this.point(event), down: false, button: event.button, hasDown: true });
    });
    this.on(canvas, 'pointermove', event => {
      this.input({ type: 'mouse', ...this.point(event), down: (event.buttons & 1) !== 0, button: 0, hasDown: false });
    });
    this.on(canvas, 'wheel', event => {
      event.preventDefault();
      this.input({ type: 'wheel', dx: event.deltaX, dy: event.deltaY });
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
    this.onWindow('keydown', event => {
      // Native button activation also uses Space/Enter. Leaving preventDefault()
      // active for those controls makes the player chrome itself inaccessible
      // from the keyboard, so only the stage/canvas path is captured here.
      if (interactiveTarget(event.target)) return;
      // 実行中だけ既定動作を止める。停止中・未読込の埋め込みでは Space/矢印で
      // ホストページをスクロールできるようにする。キー入力自体は実行状態に
      // 関わらず runtime へ届ける（再開直前の押下を逃さないため）。
      if (this.running && (event.key === ' ' || event.key === 'Space' || event.key.startsWith('Arrow'))) event.preventDefault();
      this.pressedKeys.set(captureKey(event), browserKey(event.key));
      this.input({ type: 'key', key: browserKey(event.key), down: true, keyCode: browserKeyCode(event) });
    });
    this.onWindow('keyup', event => {
      // Focus may move from the stage to a button between down and up (for
      // example Shift+Tab). Release events belong to the key capture started on
      // the stage even when the focused control would otherwise own them.
      // dead key では keyup 側だけ "Dead" になることがあり、runtime はその
      // 文字を無視する。押下時に実際に登録した key で解放しないと押下状態が
      // 残るため、capture した元の key を送る。
      const capture = captureKey(event);
      const pressed = this.pressedKeys.get(capture);
      if (pressed !== undefined && this.pressedKeys.delete(capture))
        this.input({ type: 'key', key: pressed, down: false, keyCode: browserKeyCode(event) });
    });
    this.onWindow('blur', () => {
      for (const key of this.pressedKeys.values()) this.input({ type: 'key', key, down: false, keyCode: -1 });
      this.pressedKeys.clear();
    });
  }

  destroy() {
    this.destroyed = true;
    if (this.stepTimer) { clearInterval(this.stepTimer); this.stepTimer = 0; }
    this.stopAudio();
    this.worker.terminate();
    for (const p of this.pending.values()) { clearTimeout(p.timeout); p.reject(Error('player destroyed')); }
    this.pending.clear();
    for (const dispose of this.disposers) dispose();
    this.disposers.length = 0;
    for (const entry of this.assets.values()) if (entry instanceof ImageBitmap) entry.close();
    for (const url of this.imageUrls) URL.revokeObjectURL(url);
    this.imageUrls = [];
    this.assets.clear();
    void this.audioContext?.close().catch(() => {});
  }
}
