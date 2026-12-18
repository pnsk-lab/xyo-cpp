// playground が使うブラウザ内 LLVM ツールチェーン（wasm 約60MB）を
// dist/llvm-assets へコピーする。git には含めず、CI ではリリース
// アセット web-assets-v1 からダウンロードしておく（docs.yml 参照）。
import { cpSync, existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const root = fileURLToPath(new URL('..', import.meta.url));
const source = root + '/../../packages/xyo-cpp/web/llvm-jit/public/llvm-assets';
const target = root + '/dist/llvm-assets';
if (!existsSync(source + '/xyo_browser_ir.wasm')) {
  console.error('llvm-assets missing: download the web-assets-v1 release tarball into packages/xyo-cpp/web/llvm-jit/public/ first');
  process.exit(1);
}
cpSync(source, target, { recursive: true });
console.log('copied llvm-assets into dist');
