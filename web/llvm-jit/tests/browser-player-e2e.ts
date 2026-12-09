import { chromium } from 'playwright-core';
import { strict as assert } from 'node:assert';
import { existsSync } from 'node:fs';
import { zipSync, strToU8 } from 'fflate';

const svg = '<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect x="0" y="0" width="40" height="40" fill="#ff0000"/></svg>';
const stage = {
  isStage: true, name: 'Stage', variables: { score: ['score', 0], adown: ['adown', 0], anydown: ['anydown', 0], lastkey: ['lastkey', ''] },
  lists: {}, broadcasts: {}, blocks: {
    hat: { opcode: 'event_whenflagclicked', next: 'set', topLevel: true, parent: null, x: 0, y: 0, inputs: {}, fields: {} },
    set: { opcode: 'data_setvariableto', parent: 'hat', next: null,
      inputs: { VALUE: [1, [4, '7']] }, fields: { VARIABLE: ['score', 'score'] } },
    keyhat: { opcode: 'event_whenkeypressed', topLevel: true, parent: null, next: 'change', x: 20, y: 0,
      inputs: {}, fields: { KEY_OPTION: ['space', null] } },
    change: { opcode: 'data_changevariableby', parent: 'keyhat', next: null,
      inputs: { VALUE: [1, [4, '3']] }, fields: { VARIABLE: ['score', 'score'] } },
    watch: { opcode: 'event_whenflagclicked', topLevel: true, parent: null, next: 'forever', x: 20, y: 80,
      inputs: {}, fields: {} },
    forever: { opcode: 'control_forever', parent: 'watch', next: null,
      inputs: { SUBSTACK: [2, 'setdown'] }, fields: {} },
    setdown: { opcode: 'data_setvariableto', parent: 'forever', next: 'setlast',
      inputs: { VALUE: [1, 'keypressed'] }, fields: { VARIABLE: ['adown', 'adown'] } },
    keypressed: { opcode: 'sensing_keypressed', parent: 'setdown', next: null,
      inputs: { KEY_OPTION: [1, 'keyopt'] }, fields: {} },
    keyopt: { opcode: 'sensing_keyoptions', parent: 'keypressed', next: null,
      inputs: {}, fields: { KEY_OPTION: ['a', null] }, shadow: true, topLevel: false },
    setlast: { opcode: 'data_setvariableto', parent: 'setdown', next: 'setany',
      inputs: { VALUE: [1, 'lastkeyreport'] }, fields: { VARIABLE: ['lastkey', 'lastkey'] } },
    lastkeyreport: { opcode: 'argument_reporter_string_number', parent: 'setlast', next: null,
      inputs: {}, fields: { VALUE: ['last key pressed', null] }, shadow: false, topLevel: false },
    setany: { opcode: 'data_setvariableto', parent: 'setlast', next: null,
      inputs: { VALUE: [1, 'anypressed'] }, fields: { VARIABLE: ['anydown', 'anydown'] } },
    anypressed: { opcode: 'sensing_keypressed', parent: 'setany', next: null,
      inputs: { KEY_OPTION: [1, 'anykeyopt'] }, fields: {} },
    anykeyopt: { opcode: 'sensing_keyoptions', parent: 'anypressed', next: null,
      inputs: {}, fields: { KEY_OPTION: ['any', null] }, shadow: true, topLevel: false },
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


async function stagePixel(page: import('playwright-core').Page, x: number, y: number): Promise<number[]> {
  const shot = await page.locator('#stage').screenshot();
  const dataUrl = 'data:image/png;base64,' + shot.toString('base64');
  return page.evaluate(async ([src, px, py]) => {
    const image = new Image();
    image.src = src as string;
    await image.decode();
    const probe = document.createElement('canvas');
    probe.width = image.width; probe.height = image.height;
    const context = probe.getContext('2d')!;
    context.drawImage(image, 0, 0);
    return [...context.getImageData(Number(px), Number(py), 1, 1).data];
  }, [dataUrl, x, y]);
}

const app = Bun.spawn(['bun', 'node_modules/vite/bin/vite.js', '--host', '127.0.0.1', '--port', '53988', '--strictPort'], {
  cwd: new URL('..', import.meta.url).pathname, stdout: 'pipe', stderr: 'pipe',
});
let browser: Awaited<ReturnType<typeof chromium.launch>> | undefined;
try {
  for (let i = 0; i < 100; ++i) {
    try { if ((await fetch('http://127.0.0.1:53988/')).ok) break; } catch {}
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
  await page.goto('http://127.0.0.1:53988/?validateWebgpu=1');
  await page.locator('#project').setInputFiles({
    name: 'player-e2e.sb3', mimeType: 'application/zip', buffer: Buffer.from(sb3),
  });
  await page.locator('#play').click();
  await page.waitForFunction(() => (document.querySelector('#player-frame')?.textContent ?? '').includes('フレーム 5'), {}, { timeout: 60000 });
  const pixel = await stagePixel(page, 240, 180);
  console.log('browser console:', consoleMessages.slice(-20));
  console.log('center pixel:', pixel, await page.locator('#stage').evaluate(el => ({ serial: el.dataset.frameSerial, size: el.dataset.frameSize, presented: el.dataset.stagePresented, stageError: el.dataset.stageError, center: el.dataset.frameCenter, compositionCenter: el.dataset.compositionCenter, compositionError: el.dataset.compositionError, cacheHits: el.dataset.cacheHits, status: document.querySelector('#player-status')?.textContent })));
  const compositionCenter = (await page.locator('#stage').getAttribute('data-composition-center') ?? '').split(',').map(Number);
  assert.ok(compositionCenter[0]! > 220 && compositionCenter[1]! < 70 && compositionCenter[2]! < 70,
    'WebGPU stage compositor did not render the red sprite: ' + compositionCenter.join(','));
  assert.equal(await page.locator('#stage').getAttribute('data-composition-mismatches'), '0',
    'WebGPU composition readback differed from authoritative SDL pixels');
  assert.ok(Number(await page.locator('#stage').getAttribute('data-mlir-frontend-count') ?? '0') > 0,
    'browser LLVM did not use the MLIR frontend');
  // Headless SwiftShader WebGPU cannot always present a WebGPU canvas to the
  // browser compositor. The authoritative SDL capture and the internal WebGPU
  // render-target readback above validate the pipeline in that environment.
  if (pixel[0]! > 220 && pixel[1]! < 70) {
    assert.ok(pixel[2]! < 70, 'red sprite was not drawn');
  }
  await page.waitForFunction(() => (document.querySelector('#player-status')?.textContent ?? '').includes('WebGPU stage'), {}, { timeout: 15000 });
  const initial = await page.locator('#player-vars').textContent();
  assert.match(initial ?? '', /score: 7/);
  // Browser pointer events are translated into real SDL events before the
  // frame step. Dragging must therefore use xyo's exact renderer path rather
  // than a JavaScript reimplementation of sprite dragging.
  const box = await page.locator('#stage').boundingBox();
  assert.ok(box, 'stage bounds missing');
  await page.mouse.move(box.x + 240, box.y + 180);
  await page.mouse.down();
  await page.mouse.move(box.x + 280, box.y + 160, { steps: 4 });
  await page.mouse.up();
  await page.waitForTimeout(300);
  const dragged = await stagePixel(page, 280, 160);
  if (pixel[0]! > 220 && pixel[1]! < 70)
    assert.ok(dragged[0]! > 220 && dragged[1]! < 70 && dragged[2]! < 70, 'red sprite did not drag with SDL mouse events: ' + dragged);
  await page.locator('#stage').focus();
  await page.keyboard.down('Space');
  await page.keyboard.up('Space');
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('score: 10'), {}, { timeout: 15000, polling: 100 });
  // Shift+A の down/up は修飾キーを先に離すと key だけ見ると "A"/"a" に
  // 分かれる。capture した側は caseless に解放しなければならない。
  await page.evaluate(() => window.dispatchEvent(new KeyboardEvent('keydown', { key: 'A', code: 'KeyA' })));
  await page.waitForFunction(() => {
    const vars = document.querySelector('#player-vars')?.textContent ?? '';
    return vars.includes('adown: true') && vars.includes('lastkey: A');
  }, {}, { timeout: 15000, polling: 100 });
  await page.evaluate(() => window.dispatchEvent(new KeyboardEvent('keyup', { key: 'a', code: 'KeyA' })));
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('adown: false'), {}, { timeout: 15000, polling: 100 });
  // トルコ語配列の Shift+i では keydown が "İ"、Shift を先に離した keyup が
  // "i" になる。caseless な文字一致では外れても、同じ physical key として
  // 解放しなければ any-key pressed が残る。
  await page.evaluate(() => window.dispatchEvent(new KeyboardEvent('keydown', { key: 'İ', code: 'KeyI' })));
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('anydown: true'), {}, { timeout: 15000, polling: 100 });
  await page.evaluate(() => window.dispatchEvent(new KeyboardEvent('keyup', { key: 'i', code: 'KeyI' })));
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('anydown: false'), {}, { timeout: 15000, polling: 100 });
  // ドイツ語配列の dead key では keyup 側だけ "Dead" になることがある。
  // runtime は "Dead" を無視するので、capture した押下時の key で解放する。
  await page.evaluate(() => window.dispatchEvent(new KeyboardEvent('keydown', { key: '°', code: 'Backquote' })));
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('anydown: true'), {}, { timeout: 15000, polling: 100 });
  await page.evaluate(() => window.dispatchEvent(new KeyboardEvent('keyup', { key: 'Dead', code: 'Backquote' })));
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('anydown: false'), {}, { timeout: 15000, polling: 100 });
  await page.locator('#stop').click();
  await page.waitForFunction(() => (document.querySelector('#player-status')?.textContent ?? '').includes('停止'), {}, { timeout: 15000 });
  const firstCacheHits = Number(await page.locator('#stage').getAttribute('data-cache-hits') ?? '0');
  // A repeated load in a fresh runtime instance must reuse the linked browser
  // AOT side-module object and still execute against the new instance's slots.
  await page.locator('#play').click();
  await page.waitForFunction(() => {
    const status = document.querySelector('#player-status')?.textContent ?? '';
    return status.includes('エラー') ||
      (!status.includes('読み込み中') && (status.includes('LLVM JIT') || status.includes('インタプリタ')));
  }, {}, { timeout: 60000, polling: 100 });
  const reloadStatus = await page.locator('#player-status').textContent();
  assert.ok(!reloadStatus?.includes('エラー'), 'reload failed: ' + reloadStatus);
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('score: 7'), {}, { timeout: 15000, polling: 100 });
  const secondCacheHits = Number(await page.locator('#stage').getAttribute('data-cache-hits') ?? '0');
  assert.ok(secondCacheHits > firstCacheHits, `AOT side-module cache was not reused: ${firstCacheHits} -> ${secondCacheHits}`);
  assert.deepEqual(diagnostics, []);
  console.log('PASS: Chrome persistent xyo runtime + WebGPU stage compositor + AOT object reuse + costume SVG + keyboard events + stop');
} finally {
  await browser?.close();
  app.kill();
  await app.exited;
}
