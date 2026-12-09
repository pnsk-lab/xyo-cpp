import { BrowserIrCompiler, type XyoBrowserIrModule } from './browser-ir-compiler';

// llvm-assets のルート。既定は origin 直下（vite app の public/）。ライブラリ
// 利用時は pack 済み dist 内のパスをホストページが worker 経由で注入する。
let assetRoot = '/llvm-assets/';
export function setAssetRoot(root: string) {
  assetRoot = root.endsWith('/') ? root : root + '/';
}
import type { XyoUnifiedModule } from './unified-runtime';

export async function loadEmscriptenModule<T>(stem: string, extraOptions: Record<string, unknown> = {}): Promise<T> {
  if (!/^[a-z][a-z0-9_]*$/.test(stem)) throw Error('invalid Emscripten artifact name');
  const root = assetRoot;
  const [javascript, binary] = await Promise.all([
    fetch(root + stem + '.mjs'), fetch(root + stem + '.wasm'),
  ]);
  if (!javascript.ok || !binary.ok) throw Error(stem + ' artifacts are not installed');

  // Emscripten resolves the Wasm name relative to import.meta.url even when
  // wasmBinary is supplied. A blob: module URL therefore breaks findWasmBinary.
  // Import trusted same-origin static assets directly instead.
  const moduleUrl = new URL(root + stem + '.mjs', self.location.origin).href;
  const imported = await import(/* @vite-ignore */ moduleUrl) as {
    default: (options: {
      wasmBinary: Uint8Array<ArrayBuffer>;
      locateFile: (path: string) => string;
      wasmMemory?: WebAssembly.Memory;
    }) => Promise<T>
  };
  if (typeof imported.default !== 'function') throw Error('invalid Emscripten factory');
  const options: {
    wasmBinary: Uint8Array<ArrayBuffer>;
    locateFile: (path: string) => string;
    wasmMemory?: WebAssembly.Memory;
    [key: string]: unknown;
  } = {
    wasmBinary: new Uint8Array(await binary.arrayBuffer()),
    locateFile: (path) => new URL(root + path, self.location.origin).href,
    ...extraOptions,
  };
  if (stem === 'xyo_browser_unified') {
    // xyo's WASM HotSpot modules import the runtime memory directly. Supplying
    // the main memory here gives JS a stable object to pass to those instances.
    options.wasmMemory = new WebAssembly.Memory({ initial: 2048, maximum: 32768 });
  }
  return imported.default(options);
}
export const loadRuntime = (extraOptions: Record<string, unknown> = {}) =>
  loadEmscriptenModule<XyoUnifiedModule>('xyo_browser_unified', extraOptions);

export async function loadCppCompiler(): Promise<BrowserIrCompiler | undefined> {
  try {
    const binary = await fetch('/llvm-assets/xyo_browser_ir.wasm');
    if (!binary.ok) throw Error('xyo_browser_ir artifacts are not installed');
    const bytes = new Uint8Array(await binary.arrayBuffer());
    // コンパイラの世代を cache key へ混ぜるための fingerprint。
    // xyo 側の codegen/admission ロジックは全てこの wasm に入るので、
    // 修正後にデプロイが変われば古い side module は自然に無効になる。
    let fingerprint = 'unknown';
    try {
      if (crypto?.subtle) {
        const digest = await crypto.subtle.digest('SHA-256', bytes);
        fingerprint = [...new Uint8Array(digest)].map(x => x.toString(16).padStart(2, '0')).join('').slice(0, 32);
      }
    } catch { /* fingerprint stays unknown; cache still correct within a deployment */ }
    return new BrowserIrCompiler(await loadEmscriptenModule<XyoBrowserIrModule>('xyo_browser_ir'), fingerprint);
  } catch (error) {
    console.warn('optional C++ frontend unavailable:', error);
    return undefined;
  }
}
