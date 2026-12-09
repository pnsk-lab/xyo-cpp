// ライブラリエントリ。`vp pack` の出力から import して使う。
//
//   import { createXyoPlayer } from '@xyo-cpp/browser-llvm-jit';
//   const player = createXyoPlayer({ canvas });
//   await player.load(sb3bytes);
//   await player.greenFlag();
//   player.startLoop();
//
// worker と llvm-assets は pack 出力に同梱され、import.meta.url から相対解決
// される。アセットを別 origin へ置く場合は assetBase / workerUrl /
// toolWorkerUrl を明示する。
import { XyoPlayer, type XyoPlayerOptions } from './player';

export { XyoPlayer };
export type { XyoPlayerOptions };

export type XyoEmbeddedPlayerOptions = XyoPlayerOptions;

export function createXyoPlayer(options: XyoEmbeddedPlayerOptions): XyoPlayer {
  // canonical な `new Worker(new URL(...))` 形にすることで、消費側の
  // バンドラ（vite/webpack）が worker entry を静的に検出して正しく再バンドル
  // する。単なる URL 渡しだと asset コピーになり、worker 内の import が
  // 消費側ビルドで解決されない。
  const createWorker = options.createWorker ??
    (() => new Worker(new URL('./player-worker.js', import.meta.url), { type: 'module' }));
  const toolWorkerUrl = options.toolWorkerUrl ?? new URL('./worker.js', import.meta.url);
  const assetBase = options.assetBase ?? new URL('./llvm-assets/', import.meta.url).href;
  return new XyoPlayer({ ...options, createWorker, toolWorkerUrl, assetBase });
}
