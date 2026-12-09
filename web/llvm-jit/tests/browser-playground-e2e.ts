// playground.html（pack 済みライブラリの import で動くページ）の E2E。
// player e2e と同じ sb3 を使い、ライブラリ経路で LLVM JIT + WebGPU stage が
// 成立することを検証する。事前に `vp pack` + copy-lib-assets が必要。
import { chromium } from 'playwright-core';
import { strict as assert } from 'node:assert';
import { existsSync } from 'node:fs';
import { zipSync, strToU8 } from 'fflate';

if (!existsSync(new URL('../dist-lib/index.js', import.meta.url).pathname))
  throw Error('dist-lib missing: run `vp pack` before the playground e2e');

const svg = '<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect x="0" y="0" width="40" height="40" fill="#ff0000"/></svg>';
const stage = {
  isStage: true, name: 'Stage', variables: { score: ['score', 0] },
  lists: {}, broadcasts: {}, blocks: {
    hat: { opcode: 'event_whenflagclicked', next: 'set', topLevel: true, parent: null, x: 0, y: 0, inputs: {}, fields: {} },
    set: { opcode: 'data_setvariableto', parent: 'hat', next: null,
      inputs: { VALUE: [1, [4, '7']] }, fields: { VARIABLE: ['score', 'score'] } },
  }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
};
const sprite = {
  isStage: false, name: 'Square', variables: {}, lists: {}, broadcasts: {}, blocks: {},
  costumes: [{ name: 'Red', assetId: 'red', md5ext: 'red.svg', dataFormat: 'svg',
    rotationCenterX: 20, rotationCenterY: 20, bitmapResolution: 1 }],
  sounds: [], x: 0, y: 0, direction: 90, size: 100, visible: true,
  currentCostume: 0, rotationStyle: 'all around', layerOrder: 1, draggable: true,
};
const sb3 = zipSync({
  'project.json': strToU8(JSON.stringify({
    targets: [stage, sprite], monitors: [], extensions: [], meta: { semver: '3.0.0' },
  })),
  'red.svg': strToU8(svg),
});

// XYO_NO_SERVER=1 なら外部に立てたサーバを使う（astro サイト検証など）。
// XYO_PLAYGROUND_URL でページ URL を上書きできる。
const app: { kill: () => void; exited: Promise<unknown> } = process.env.XYO_NO_SERVER
  ? { kill() {}, exited: Promise.resolve(0) }
  : Bun.spawn(['node_modules/.bin/vp', process.env.XYO_PREVIEW ? 'preview' : 'dev', '--host', '127.0.0.1', '--port', '53989', '--strictPort'], {
  cwd: new URL('..', import.meta.url).pathname, stdout: 'pipe', stderr: 'pipe',
});
const pageUrl = process.env.XYO_PLAYGROUND_URL ?? 'http://127.0.0.1:53989/playground.html';
let browser: Awaited<ReturnType<typeof chromium.launch>> | undefined;
try {
  for (let i = 0; i < 100; ++i) {
    try { if ((await fetch(pageUrl)).ok) break; } catch {}
    await Bun.sleep(100);
    if (i === 99) throw Error('Vite did not start');
  }
  browser = await chromium.launch({
    executablePath: existsSync('/usr/bin/google-chrome-stable') ? '/usr/bin/google-chrome-stable' : '/home/ubuntu/.local/bin/google-chrome', headless: true,
    args: ['--no-sandbox', '--disable-dev-shm-usage', '--enable-unsafe-webgpu', '--use-webgpu-adapter=swiftshader'],
  });
  const page = await browser.newPage();
  const diagnostics: string[] = [];
  const consoleMessages: string[] = [];
  page.on('pageerror', e => diagnostics.push(e.message));
  page.on('console', e => consoleMessages.push(e.type() + ': ' + e.text()));
  await page.goto(pageUrl + (pageUrl.includes('?') ? '&' : '?') + 'validateWebgpu=1');
  await page.locator('#project').setInputFiles({
    name: 'playground-e2e.sb3', mimeType: 'application/zip', buffer: Buffer.from(sb3),
  });
  await page.locator('#play').click();
  await page.waitForFunction(() => (document.querySelector('#player-frame')?.textContent ?? '').includes('フレーム 5'), {}, { timeout: 60000 });
  const status = await page.locator('#player-status').textContent();
  console.log('status:', status);
  assert.ok(status?.includes('LLVM JIT'), 'packed library did not compile with LLVM JIT: ' + status);
  const compositionCenter = (await page.locator('#stage').getAttribute('data-composition-center') ?? '').split(',').map(Number);
  assert.ok(compositionCenter[0]! > 220 && compositionCenter[1]! < 70 && compositionCenter[2]! < 70,
    'WebGPU stage compositor did not render the red sprite: ' + compositionCenter.join(','));
  assert.equal(await page.locator('#stage').getAttribute('data-composition-mismatches'), '0',
    'WebGPU composition readback differed from authoritative SDL pixels');
  assert.ok(Number(await page.locator('#stage').getAttribute('data-mlir-frontend-count') ?? '0') > 0,
    'browser LLVM did not use the MLIR frontend');
  const vars = await page.locator('#player-vars').textContent();
  assert.match(vars ?? '', /score: 7/);
  await page.locator('#stop').click();
  await page.waitForFunction(() => (document.querySelector('#player-status')?.textContent ?? '').includes('停止'), {}, { timeout: 15000 });
  assert.deepEqual(diagnostics, []);
  console.log('PASS: playground page runs on the vp-pack library import (LLVM JIT + MLIR + WebGPU stage)');
} finally {
  await browser?.close();
  app.kill();
  await app.exited;
  // vp は vite を子プロセスとして起動し、kill が伝播しないことがある
  // （特に preview）。孤児が port を握ると次回起動に失敗するので掃除する。
  Bun.spawnSync(['pkill', '-f', 'vite.js (preview|dev) .*53989']);
}
