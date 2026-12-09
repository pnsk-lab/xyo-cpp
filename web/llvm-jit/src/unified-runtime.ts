import { zipSync, strToU8, unzipSync } from 'fflate';
import { splitProjectForLlvm } from './split';
import { emitRuntimeIR, type RuntimeIR } from './runtime-ir';
import type { BrowserIrCompiler } from './browser-ir-compiler';
import type { LLVMPipeline } from './pipeline';
import { SideModuleCache } from './side-module-cache';

export interface XyoUnifiedModule {
  HEAPU8: Uint8Array;
  FS: { writeFile(path: string, bytes: Uint8Array): void; unlink(path: string): void };
  _malloc(length: number): number;
  _free(pointer: number): void;
  _xyo_browser_create(): number;
  _xyo_browser_destroy(handle: number): number;
  _xyo_browser_load_sb3(handle: number, ptr: number, length: number): number;
  _xyo_browser_green_flag(handle: number): number;
  _xyo_browser_step(handle: number): number;
  _xyo_browser_clock(handle: number, ms: number): number;
  _xyo_browser_work_passes(handle: number, passes: number): number;
  _xyo_browser_seed(handle: number, seed: number): number;
  _xyo_browser_stage_width(handle: number): number;
  _xyo_browser_stage_height(handle: number): number;
  _xyo_browser_key(handle: number, key: number, down: number, keyCode: number): number;
  _xyo_browser_mouse(handle: number, x: number, y: number, down: number, button: number, hasDown: number): number;
  _xyo_browser_wheel(handle: number, dx: number, dy: number): number;
  _xyo_browser_answer(handle: number, text: number): number;
  _xyo_browser_audio_count(handle: number): number;
  _xyo_browser_audio_kind(handle: number, index: number): number;
  _xyo_browser_audio_id(handle: number, index: number): number;
  _xyo_browser_audio_bytes(handle: number, index: number): number;
  _xyo_browser_audio_size(handle: number, index: number): number;
  _xyo_browser_audio_format(handle: number, index: number): number;
  _xyo_browser_audio_volume(handle: number, index: number): number;
  _xyo_browser_audio_pitch(handle: number, index: number): number;
  _xyo_browser_audio_pan(handle: number, index: number): number;
  _xyo_browser_audio_consume(handle: number): number;
  _xyo_browser_audio_complete(handle: number, id: number): number;
  _xyo_browser_stop(handle: number): number;
  _xyo_browser_snapshot(handle: number): number;
  _xyo_browser_exact_renderer(handle: number): number;
  _xyo_browser_frame_capture(handle: number, enabled: number): number;
  _xyo_browser_frame_pixels(handle: number): number;
  _xyo_browser_frame_width(handle: number): number;
  _xyo_browser_frame_height(handle: number): number;
  _xyo_browser_frame_serial(handle: number): number;
  _xyo_browser_error(handle: number): number;
  _xyo_browser_abi_descriptor(handle?: number): number;
  _xyo_webgpu_ready(): number;
  _xyo_llvm_prepare(handle: number, hat: number): number;
  _xyo_llvm_expect_slots(handle: number, count: number): number;
  _xyo_llvm_bind_slot(handle: number, address: number, kind: number, key: number, size: number): number;
  _xyo_llvm_is_sealed(handle: number): number;
  _xyo_llvm_dlopen(handle: number, path: number): number;
  _xyo_llvm_dlsym(opened: number, name: number): number;
  _xyo_llvm_invoke(handle: number, entry: number): void;
  _xyo_llvm_register_script(handle: number, key: number, entry: number): number;
  _xyo_llvm_register_coro_script(handle: number, key: number, entry: number, resume: number, done: number, destroy: number): number;
  _xyo_llvm_release(handle: number): void;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

/** Silence exactly one already-compiled green-flag script in a project copy.
 * Body blocks may remain as orphans; Scratch only executes blocks reachable
 * from a hat, and orphan preservation keeps unrelated shared shadows intact.
 */
function silenceCompiledScript(project: unknown, targetIndex: number, hat: string): unknown | undefined {
  if (!isRecord(project) || !Array.isArray(project.targets)) return undefined;
  let copy: unknown;
  try { copy = JSON.parse(JSON.stringify(project)); } catch { return undefined; }
  if (!isRecord(copy) || !Array.isArray(copy.targets)) return undefined;
  const target = copy.targets[targetIndex];
  if (!isRecord(target) || !isRecord(target.blocks)) return undefined;
  const hatBlock = target.blocks[hat];
  if (!isRecord(hatBlock) || hatBlock.topLevel !== true) return undefined;
  hatBlock.next = null;
  return copy;
}

interface GreenFlagScriptRef { target: number; hat: string }
interface CompiledSide {
  ir: RuntimeIR;
  side: Uint8Array;
  target: number;
  hat: string;
  key: string;
  exportName: string;
  entry: number;
  resume: number;
  done: number;
  destroy: number;
}

const sharedSideModuleCache = new SideModuleCache();

const compilableHatOpcodes = new Set([
  'event_whenflagclicked',
  'event_whenkeypressed',
  'event_whenthisspriteclicked',
  'event_whentouchingobject',
  'event_whenstageclicked',
  'event_whenbackdropswitchesto',
  'event_whengreaterthan',
  'event_whenbroadcastreceived',
  'control_start_as_clone',
]);

function greenFlagScripts(project: unknown): GreenFlagScriptRef[] {
  if (!isRecord(project) || !Array.isArray(project.targets)) return [];
  const result: GreenFlagScriptRef[] = [];
  project.targets.forEach((targetValue, target) => {
    if (!isRecord(targetValue) || !isRecord(targetValue.blocks)) return;
    for (const [id, block] of Object.entries(targetValue.blocks)) {
      if (isRecord(block) && block.topLevel === true &&
          typeof block.opcode === 'string' && compilableHatOpcodes.has(block.opcode))
        result.push({ target, hat: id });
    }
  });
  return result;
}


function instrumentCompiledScripts(project: unknown, scripts: CompiledSide[]): unknown | undefined {
  let copy: unknown;
  try { copy = JSON.parse(JSON.stringify(project)); } catch { return undefined; }
  if (!isRecord(copy) || !Array.isArray(copy.targets)) return undefined;
  for (const script of scripts) {
    const target = copy.targets[script.target];
    if (!isRecord(target) || !isRecord(target.blocks)) return undefined;
    const hatBlock = target.blocks[script.hat];
    if (!isRecord(hatBlock) || hatBlock.topLevel !== true) return undefined;
    const bridgeId = '__xyo_compiled_' + script.key;
    target.blocks[bridgeId] = {
      opcode: 'xyo_compiled_script',
      next: null,
      parent: script.hat,
      inputs: {},
      fields: { XYO_KEY: [script.key, null] },
      topLevel: false,
      shadow: false,
    };
    // Keep the original body as unreachable orphan blocks. The scheduler-visible
    // bridge preserves exact thread ordering while the trusted LLVM entry does
    // the atomic straight-line/warp work through the shared xyo Runtime.
    hatBlock.next = bridgeId;
  }
  return copy;
}

/** Runs a narrowly admitted SB3 script in the same xyo::Runtime as the
 * interpreter. Unsupported input is interpreted in full, never dropped.
 * The codegen is a limited TS bridge; the C++ jitEmitScript metadata compiler
 * will replace it when LLVM itself is available as an Emscripten binary.
 */
export class UnifiedSB3Executor {
  readonly handle: number;
  private entry = 0;
  private compiledSides: CompiledSide[] = [];
  private disposed = false;
  private legacySideCounter = 0;
  private compiled = false;
  private frontend: RuntimeIR['source'] | undefined;
  private fallbackDiagnostic: string | undefined;
  private scriptDiagnostics: string[] = [];
  private readonly encoder = new TextEncoder();
  private readonly decoder = new TextDecoder();

  constructor(private readonly m: XyoUnifiedModule, private readonly compiler: LLVMPipeline,
              private readonly cppCompiler?: BrowserIrCompiler) {
    this.handle = m._xyo_browser_create();
    if (!this.handle) throw Error('xyo browser create failed');
  }

  get mode(): 'llvm' | 'interpreter' { return this.compiled ? 'llvm' : 'interpreter'; }
  get compilerBackend(): RuntimeIR['source'] | undefined { return this.frontend; }
  get compiledCount(): number { return this.compiledSides.length; }
  get mlirFrontendCount(): number { return this.compiledSides.filter(side => side.ir.mlirFrontend === true).length; }
  get megaOptimizedCount(): number {
    return this.compiledSides.filter(side => side.ir.megaGotoFused === true || (side.ir.megaPartialInlined ?? 0) > 0).length;
  }
  get compileDiagnostic(): string | undefined { return this.fallbackDiagnostic; }
  get compileDiagnostics(): readonly string[] { return this.scriptDiagnostics; }
  get compileCacheHits(): number { return sharedSideModuleCache.hits; }
  get exactRenderer(): boolean { return this.m._xyo_browser_exact_renderer(this.handle) === 1; }
  setFrameCapture(enabled: boolean): void {
    this.ensureActive();
    this.m._xyo_browser_frame_capture(this.handle, enabled ? 1 : 0);
  }
  webgpuReady(): number {
    this.ensureActive();
    return this.m._xyo_webgpu_ready();
  }
  framePixels(): { pixels: Uint8Array; width: number; height: number; serial: number } | undefined {
    const width = this.m._xyo_browser_frame_width(this.handle);
    const height = this.m._xyo_browser_frame_height(this.handle);
    const pointer = this.m._xyo_browser_frame_pixels(this.handle);
    const serial = this.m._xyo_browser_frame_serial(this.handle);
    if (!width || !height || !pointer || !serial) return undefined;
    return { pixels: this.m.HEAPU8.subarray(pointer, pointer + width * height * 4), width, height, serial };
  }
  framePixel(x: number, y: number): number[] | undefined {
    const frame = this.framePixels();
    if (!frame) return undefined;
    x = Math.max(0, Math.min(frame.width - 1, Math.floor(x)));
    y = Math.max(0, Math.min(frame.height - 1, Math.floor(y)));
    const offset = (y * frame.width + x) * 4;
    return [...frame.pixels.subarray(offset, offset + 4)];
  }
  get stageWidth(): number { return this.m._xyo_browser_stage_width(this.handle); }
  get stageHeight(): number { return this.m._xyo_browser_stage_height(this.handle); }

  private ensureActive() { if (this.disposed) throw Error('unified executor already disposed'); }
  private withBytes<T>(bytes: Uint8Array, f: (ptr: number) => T): T {
    const ptr = this.m._malloc(Math.max(bytes.length, 1));
    if (!ptr) throw Error('WASM allocation failed');
    try {
      this.m.HEAPU8.set(bytes, ptr);
      return f(ptr);
    } finally { this.m._free(ptr); }
  }
  private withCString<T>(value: string, f: (ptr: number) => T): T {
    return this.withBytes(this.encoder.encode(value + '\0'), f);
  }

  private writeAndDlopen(path: string, bytes: Uint8Array): number {
    this.m.FS.writeFile(path, bytes);
    try {
      return this.withCString(path, p => this.m._xyo_llvm_dlopen(this.handle, p));
    } finally {
      // MEMFS is only the handoff mechanism for dlopen. Once dlopen returns,
      // Emscripten has instantiated (or cached) the module, so retaining the
      // temporary bytes would leak one copy per loaded project.
      try { this.m.FS.unlink(path); } catch { /* already absent */ }
    }
  }
  private readCString(ptr: number): string {
    if (!ptr) return '';
    const bytes = this.m.HEAPU8;
    let end = ptr;
    while (end < bytes.length && bytes[end]) end++;
    return this.decoder.decode(bytes.subarray(ptr, end));
  }
  private error(): Error { return Error(this.readCString(this.m._xyo_browser_error(this.handle)) || 'xyo runtime call failed'); }
  private checkAbi(): void {
    const descriptor = this.readCString(this.m._xyo_browser_abi_descriptor());
    if (!descriptor.startsWith('xyo-browser-ir-abi-v2;') || !descriptor.includes(';ptr_size=4;') ||
        !descriptor.includes(';helper_xyo_varslot_init=void(ptr,i64,ptr,ptr,i32);')) {
      throw Error('incompatible current xyo browser runtime ABI');
    }
  }
  private loadBytes(sb3: Uint8Array): void {
    const ok = this.withBytes(sb3, p => this.m._xyo_browser_load_sb3(this.handle, p, sb3.length));
    if (ok !== 1) throw this.error();
  }

  async load(sb3: Uint8Array): Promise<void> {
    this.ensureActive();
    this.m._xyo_llvm_release(this.handle);
    this.entry = 0;
    this.compiledSides = [];
    this.compiled = false;
    this.frontend = undefined;
    this.fallbackDiagnostic = undefined;
    // No filtering of the project unless compilation and linking succeed.
    let ir: RuntimeIR | undefined;
    let side: Uint8Array | undefined;
    if (this.cppCompiler) {
      let archive: Record<string, Uint8Array>;
      try {
        let total = 0;
        archive = unzipSync(sb3, { filter: (file) => {
          if (file.originalSize > 16 * 1024 * 1024) throw Error('oversized ZIP entry');
          total += file.originalSize;
          if (total > 64 * 1024 * 1024) throw Error('oversized ZIP');
          return true;
        }});
      } catch (error) {
        this.fallbackDiagnostic = error instanceof Error ? error.message : String(error);
        this.loadBytes(sb3);
        return;
      }
      const json = archive['project.json'];
      if (!json) { this.loadBytes(sb3); return; }
      let project: unknown;
      try { project = JSON.parse(new TextDecoder().decode(json)); }
      catch { this.loadBytes(sb3); return; }
      const hats = greenFlagScripts(project);
      const descriptor = this.readCString(this.m._xyo_browser_abi_descriptor());
      const compiled: CompiledSide[] = [];
      const diagnostics: string[] = [];
      this.scriptDiagnostics = [];
      try { this.checkAbi(); } catch (error) {
        this.fallbackDiagnostic = error instanceof Error ? error.message : String(error);
        this.loadBytes(sb3);
        return;
      }
      for (const script of hats) {
        try {
          const cacheKey = await sharedSideModuleCache.key(sb3, descriptor + '\0irgen:' + (this.cppCompiler?.fingerprint ?? 'none'), script.target, script.hat);
          const entryName = 'xyo_browser_script_' +
            (cacheKey ? cacheKey.slice(0, 16) : script.target + '_' + compiled.length);
          let scriptIr: RuntimeIR;
          let side: Uint8Array;
          const cached = await sharedSideModuleCache.get(cacheKey);
          if (cached && cached.ir.target === script.target && cached.ir.hat === script.hat &&
              cached.ir.entry === entryName) {
            scriptIr = cached.ir;
            side = cached.side;
          } else {
            scriptIr = this.cppCompiler.compile(sb3, descriptor, script.target, script.hat, entryName);
            if (scriptIr.target !== script.target || scriptIr.hat !== script.hat)
              throw Error('C++ compiler selected a different script');
            const exportName = scriptIr.entry ?? 'xyo_browser_script';
            const result = await this.compiler.compile({
              ir: scriptIr.ir,
              exports: [exportName, ...(scriptIr.coroutine ? [exportName + "_resume", exportName + "_done", exportName + "_destroy"] : []), ...scriptIr.slots.map(slot => slot.global)],
              sideModule: true,
            });
            side = result.binary;
            // The IR text is needed only at link time. Cache the ABI metadata
            // with the linked object so repeat loads reuse the browser AOT
            // object without paying LLVM compile+link again.
            await sharedSideModuleCache.put(cacheKey, {
              side, ir: { ...scriptIr, ir: '' },
            });
          }
          const exportName = scriptIr.entry ?? 'xyo_browser_script';
          compiled.push({ ir: scriptIr, side, target: script.target, hat: script.hat, key: 'xyo_compiled_' + script.target + '_' + compiled.length, exportName, entry: 0, resume: 0, done: 0, destroy: 0 });
        } catch (error) {
          const message = error instanceof Error ? error.message : String(error);
          if (this.scriptDiagnostics.length < 16) this.scriptDiagnostics.push(script.target + ":" + script.hat + ": " + message);
          if (diagnostics.length < 4)
            diagnostics.push(message);
        }
      }
      if (!compiled.length) {
        this.fallbackDiagnostic = diagnostics.join('; ') || 'no green flag scripts admitted';
        this.loadBytes(sb3);
        return;
      }
      this.ensureActive();
      const restProject = instrumentCompiledScripts(project, compiled);
      if (restProject === undefined) {
        this.loadBytes(sb3);
        return;
      }
      const remainder = zipSync({ ...archive, 'project.json': strToU8(JSON.stringify(restProject)) });
      this.loadBytes(remainder);
      let success = false;
      try {
        for (let index = 0; index < compiled.length; ++index) {
          const item = compiled[index]!;
          if (!this.withCString(item.hat, p => this.m._xyo_llvm_prepare(this.handle, p))) throw this.error();
          if (!this.m._xyo_llvm_expect_slots(this.handle, item.ir.slots.length)) throw Error('expected slots rejected');
          // MEMFS paths are Emscripten's dlopen cache keys. Use the content-
          // addressed export name rather than the script ordinal: reloading a
          // different project at the same ordinal must never resolve to the
          // previous project's side module.
          const path = '/xyo-compiled-side-' + item.exportName + '.wasm';
          const opened = this.writeAndDlopen(path, item.side);
          if (!opened) throw this.error();
          const sym = (name: string): number => this.withCString(name, p => this.m._xyo_llvm_dlsym(opened, p));
          for (const slot of item.ir.slots) {
            const address = sym(slot.global);
            if (!address) throw Error('missing side module slot ' + slot.global);
            const key = Uint8Array.from(slot.keyHex.match(/../g) ?? [], b => parseInt(b, 16));
            if (this.withBytes(key, p => this.m._xyo_llvm_bind_slot(this.handle, address, slot.kind, p, key.length)) !== 1)
              throw Error('side module slot binding rejected');
          }
          if (!this.m._xyo_llvm_is_sealed(this.handle)) throw Error('unsealed side module');
          item.entry = sym(item.exportName);
          if (!item.entry) throw Error('missing side module entry');
          if (item.ir.coroutine) {
            item.resume = sym(item.exportName + '_resume');
            item.done = sym(item.exportName + '_done');
            item.destroy = sym(item.exportName + '_destroy');
            if (!item.resume || !item.done || !item.destroy) throw Error('missing side module coroutine entry');
            if (!this.withCString(item.key, p => this.m._xyo_llvm_register_coro_script(this.handle, p, item.entry, item.resume, item.done, item.destroy)))
              throw Error('compiled coroutine scheduler registration rejected');
          } else if (!this.withCString(item.key, p => this.m._xyo_llvm_register_script(this.handle, p, item.entry))) {
            throw Error('compiled script scheduler registration rejected');
          }
        }
        this.compiledSides = compiled;
        this.compiled = true;
        this.frontend = 'cpp-jit-emit';
        success = true;
      } finally {
        if (!success) {
          this.compiledSides = [];
          this.m._xyo_llvm_release(this.handle);
          this.loadBytes(sb3);
        }
      }
      if (!success) this.fallbackDiagnostic = 'compiled side module rejected';
      return;
    }
    try {
      this.checkAbi();
      ir = emitRuntimeIR(sb3);
      const result = await this.compiler.compile({
        ir: ir.ir,
        exports: ['xyo_browser_script', ...ir.slots.map(s => s.global)],
        sideModule: true,
      });
      side = result.binary;
    } catch (error) {
      this.fallbackDiagnostic = error instanceof Error ? error.message : String(error);
      this.loadBytes(sb3);
      return;
    }
    this.ensureActive();
    // The splitter retains the hat but removes its interpreted body; only
    // activate that split if the module and all slots bind successfully.
    let archive: Record<string, Uint8Array>;
    try {
      let total = 0;
      archive = unzipSync(sb3, { filter: (file) => {
        if (file.originalSize > 16 * 1024 * 1024) throw Error('oversized ZIP entry');
        total += file.originalSize;
        if (total > 64 * 1024 * 1024) throw Error('oversized ZIP');
        return true;
      }});
    } catch { this.loadBytes(sb3); return; }
    const json = archive['project.json'];
    if (!json) { this.loadBytes(sb3); return; }
    const project = JSON.parse(new TextDecoder().decode(json)) as unknown;
    if (!ir || !side) {
      this.loadBytes(sb3);
      return;
    }
    let restProject: unknown | undefined;
    if (ir.source === 'cpp-jit-emit') {
      restProject = silenceCompiledScript(project, ir.target, ir.hat);
    } else {
      const split = splitProjectForLlvm(project);
      if (split.ok && split.admitted.length === 1 && split.skipped.length === 0) restProject = split.rest;
    }
    if (restProject === undefined) {
      this.loadBytes(sb3);
      return;
    }
    const remainder = zipSync({ ...archive, 'project.json': strToU8(JSON.stringify(restProject)) });
    this.loadBytes(remainder);
    let success = false;
    try {
      if (!this.withCString(ir.hat, p => this.m._xyo_llvm_prepare(this.handle, p))) throw this.error();
      if (!this.m._xyo_llvm_expect_slots(this.handle, ir.slots.length)) throw Error('expected slots rejected');
      const descriptor = this.readCString(this.m._xyo_browser_abi_descriptor());
      const moduleKey = await sharedSideModuleCache.key(sb3, descriptor, -1, 'legacy');
      const path = '/xyo-compiled-side-' + (moduleKey ?? 'uncached-' + (++this.legacySideCounter)) + '.wasm';
      const opened = this.writeAndDlopen(path, side);
      if (!opened) throw this.error();
      const sym = (name: string): number => this.withCString(name, p => this.m._xyo_llvm_dlsym(opened, p));
      for (const slot of ir.slots) {
        const address = sym(slot.global);
        if (!address) throw Error('missing side module slot ' + slot.global);
        const key = Uint8Array.from(slot.keyHex.match(/../g) ?? [], b => parseInt(b, 16));
        if (this.withBytes(key, p => this.m._xyo_llvm_bind_slot(this.handle, address, slot.kind, p, key.length)) !== 1) {
          throw Error('side module slot binding rejected');
        }
      }
      if (!this.m._xyo_llvm_is_sealed(this.handle)) throw Error('unsealed side module');
      this.entry = sym('xyo_browser_script');
      if (!this.entry) throw Error('missing side module entry');
      this.compiled = true;
      this.frontend = ir.source;
      success = true;
    } finally {
      if (!success) {
        this.entry = 0;
        this.m._xyo_llvm_release(this.handle);
        this.loadBytes(sb3);
      }
    }
  }

  greenFlag(): void {
    this.ensureActive();
    if (this.m._xyo_browser_green_flag(this.handle) !== 1) throw this.error();
    if (this.entry) this.m._xyo_llvm_invoke(this.handle, this.entry);
  }
  step(): void {
    this.ensureActive();
    if (this.m._xyo_browser_step(this.handle) !== 1) throw this.error();
  }
  setClock(ms: number): void {
    this.ensureActive();
    if (this.m._xyo_browser_clock(this.handle, ms) !== 1) throw this.error();
  }
  setDeterministicWorkPasses(passes: number): void {
    this.ensureActive();
    if (this.m._xyo_browser_work_passes(this.handle, passes) !== 1) throw this.error();
  }
  seedRandom(seed: number): void {
    this.ensureActive();
    if (this.m._xyo_browser_seed(this.handle, seed) !== 1) throw this.error();
  }
  key(key: string, down: boolean, keyCode = -1): void {
    this.ensureActive();
    if (this.withCString(key, p => this.m._xyo_browser_key(this.handle, p, down ? 1 : 0, keyCode)) !== 1)
      throw this.error();
  }
  mouse(x: number, y: number, down: boolean, button: number, hasDown: boolean): void {
    this.ensureActive();
    if (this.m._xyo_browser_mouse(this.handle, x, y, down ? 1 : 0, button, hasDown ? 1 : 0) !== 1)
      throw this.error();
  }
  wheel(dx: number, dy: number): void {
    this.ensureActive();
    if (this.m._xyo_browser_wheel(this.handle, dx, dy) !== 1) throw this.error();
  }
  answer(text: string): void {
    this.ensureActive();
    if (this.withCString(text, p => this.m._xyo_browser_answer(this.handle, p)) !== 1)
      throw this.error();
  }
  audioEvents(): Array<{
    kind: number; id: number; format: string; bytes: Uint8Array;
    volume: number; pitch: number; pan: number;
  }> {
    this.ensureActive();
    const m = this.m;
    const count = m._xyo_browser_audio_count(this.handle);
    if (!Number.isInteger(count) || count < 0 || count > 256) throw Error('invalid browser audio queue length');
    const events = [];
    for (let i = 0; i < count; ++i) {
      const kind = m._xyo_browser_audio_kind(this.handle, i);
      const id = m._xyo_browser_audio_id(this.handle, i);
      const length = m._xyo_browser_audio_size(this.handle, i);
      const pointer = m._xyo_browser_audio_bytes(this.handle, i);
      if (kind !== 1 && kind !== 2) throw Error('invalid sound event type');
      if (!Number.isInteger(length) || length < 0 || length > 8 * 1024 * 1024 ||
          (length > 0 && (!pointer || pointer + length > m.HEAPU8.length)))
        throw Error('invalid sound data pointer');
      const volume = m._xyo_browser_audio_volume(this.handle, i);
      const pitch = m._xyo_browser_audio_pitch(this.handle, i);
      const pan = m._xyo_browser_audio_pan(this.handle, i);
      if (![volume, pitch, pan].every(Number.isFinite)) throw Error('invalid audio parameters');
      events.push({
        kind, id, format: this.readCString(m._xyo_browser_audio_format(this.handle, i)),
        bytes: length ? Uint8Array.from(m.HEAPU8.subarray(pointer, pointer + length)) : new Uint8Array(),
        volume, pitch, pan,
      });
    }
    if (m._xyo_browser_audio_consume(this.handle) !== 1) throw Error('could not consume audio queue');
    return events;
  }
  completeSound(id: number): void {
    this.ensureActive();
    if (!Number.isInteger(id) || id <= 0 || id > 0xffffffff) return;
    if (this.m._xyo_browser_audio_complete(this.handle, id) !== 1) throw this.error();
  }
  snapshot(): unknown {
    this.ensureActive();
    const ptr = this.m._xyo_browser_snapshot(this.handle);
    if (!ptr) throw this.error();
    return JSON.parse(this.readCString(ptr));
  }
  stop(): void {
    this.ensureActive();
    if (this.m._xyo_browser_stop(this.handle) !== 1) throw this.error();
  }
  dispose(): void {
    if (this.disposed) return;
    this.disposed = true;
    this.m._xyo_browser_destroy(this.handle);
  }
}
