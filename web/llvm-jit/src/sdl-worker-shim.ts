/** Emscripten's SDL video backend was written for a DOM main thread. The
 * player runtime intentionally lives in a worker, so the UI transfers the
 * stage canvas here as an OffscreenCanvas. SDL only needs a very small subset
 * of document/window/canvas APIs for that canvas; input events are injected
 * through xyo Runtime APIs rather than DOM listeners.
 */
export function installSdlWorkerShim(canvas: OffscreenCanvas): void {
  const target = canvas as OffscreenCanvas & Record<string, unknown>;
  target.id = 'canvas';
  target.style ??= {};
  target.addEventListener ??= () => {};
  target.removeEventListener ??= () => {};
  target.getBoundingClientRect ??= () => ({
    left: 0, top: 0, width: canvas.width, height: canvas.height,
    right: canvas.width, bottom: canvas.height,
  });
  const documentShim = {
    querySelector: (selector: string) => selector === '#canvas' ? canvas : null,
    fullscreenEnabled: false,
    addEventListener: () => {},
    removeEventListener: () => {},
    hidden: false,
    visibilityState: 'visible',
    activeElement: null,
  };
  const define = (name: string, value: unknown) => {
    try {
      Object.defineProperty(globalThis, name, { value, configurable: true, writable: true });
    } catch {
      (globalThis as Record<string, unknown>)[name] = value;
    }
  };
  if (!('window' in globalThis)) define('window', globalThis);
  if (!('screen' in globalThis)) define('screen', { width: canvas.width, height: canvas.height });
  define('document', documentShim);
}
