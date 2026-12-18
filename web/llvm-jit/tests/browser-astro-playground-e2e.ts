// astro ドキュメントサイト（site/dist）に組み込んだ playground の E2E。
// GitHub Pages と同じく COOP/COEP なしの素の静的配信で、pack 済みライブラリ
// 経由の LLVM JIT + WebGPU stage が成立することを検証する。
// 事前に site/ で `bun run build`（copy-playground-assets まで）が必要。
import { existsSync } from 'node:fs';

const root = new URL('../../../site/dist', import.meta.url).pathname;
if (!existsSync(root + '/playground/index.html'))
  throw Error('site/dist missing: run `bun run build` in site/ before this test');
if (!existsSync(root + '/llvm-assets/xyo_browser_ir.wasm'))
  throw Error('dist/llvm-assets missing: copy-playground-assets did not run');

const types: Record<string, string> = {
  '.html': 'text/html', '.js': 'text/javascript', '.mjs': 'text/javascript',
  '.wasm': 'application/wasm', '.json': 'application/json', '.svg': 'image/svg+xml',
  '.css': 'text/css', '.map': 'application/json', '.png': 'image/png', '.webp': 'image/webp',
};
const server = Bun.serve({
  port: 53997,
  async fetch(req) {
    let path = new URL(req.url).pathname.replace(/^\/xyo-cpp\//, '');
    if (path.endsWith('/')) path += 'index.html';
    const file = Bun.file(root + '/' + path);
    if (!(await file.exists())) return new Response('not found', { status: 404 });
    const ext = path.slice(path.lastIndexOf('.'));
    return new Response(file, { headers: { 'content-type': types[ext] ?? 'application/octet-stream' } });
  },
});

process.env.XYO_NO_SERVER = '1';
process.env.XYO_PLAYGROUND_URL = 'http://127.0.0.1:53997/xyo-cpp/playground/';
try {
  await import('./browser-playground-e2e.ts');
} finally {
  server.stop(true);
}
