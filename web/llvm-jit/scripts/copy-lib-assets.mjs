// pack 出力に llvm-assets（xyo runtime / LLVM toolchain の wasm）を同梱する。
// ライブラリ利用時は import.meta.url からの相対パスで解決されるため、
// dist-lib/llvm-assets にある必要がある。
import { cp, mkdir } from 'node:fs/promises';
import { resolve } from 'node:path';

const root = resolve(import.meta.dirname, '..');
const src = resolve(root, 'public/llvm-assets');
const out = resolve(root, 'dist-lib/llvm-assets');
await mkdir(out, { recursive: true });
await cp(src, out, { recursive: true });
console.log('copied llvm-assets into dist-lib');
