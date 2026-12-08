import { chromium } from 'playwright-core';
import { strict as assert } from 'node:assert';
import { existsSync } from 'node:fs';
import { zipSync, strToU8 } from 'fflate';

const svg = '<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect x="0" y="0" width="40" height="40" fill="#ff0000"/></svg>';
const stage = {
  isStage: true, name: 'Stage', variables: { score: ['score', 0] },
  lists: {}, broadcasts: {}, blocks: {
    hat: { opcode: 'event_whenflagclicked', next: 'set', topLevel: true, parent: null, x: 0, y: 0, inputs: {}, fields: {} },
    set: { opcode: 'data_setvariableto', parent: 'hat', next: null,
      inputs: { VALUE: [1, [4, '7']] }, fields: { VARIABLE: ['score', 'score'] } },
    keyhat: { opcode: 'event_whenkeypressed', topLevel: true, parent: null, next: 'change', x: 20, y: 0,
      inputs: {}, fields: { KEY_OPTION: ['space', null] } },
    change: { opcode: 'data_changevariableby', parent: 'keyhat', next: null,
      inputs: { VALUE: [1, [4, '3']] }, fields: { VARIABLE: ['score', 'score'] } },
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
    args: ['--no-sandbox', '--disable-dev-shm-usage'],
  });
  const page = await browser.newPage();
  const diagnostics: string[] = [];
  page.on('pageerror', e => diagnostics.push(e.message));
  await page.goto('http://127.0.0.1:53988/');
  await page.locator('#project').setInputFiles({
    name: 'player-e2e.sb3', mimeType: 'application/zip', buffer: Buffer.from(sb3),
  });
  await page.locator('#play').click();
  await page.waitForFunction(() => (document.querySelector('#player-frame')?.textContent ?? '').includes('フレーム 5'), {}, { timeout: 60000 });
  const pixel = await stagePixel(page, 240, 180);
  console.log('center pixel:', pixel);
  assert.ok(pixel[0]! > 220 && pixel[1]! < 70 && pixel[2]! < 70, 'red sprite was not drawn');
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
  assert.ok(dragged[0]! > 220 && dragged[1]! < 70 && dragged[2]! < 70, 'red sprite did not drag with SDL mouse events: ' + dragged);
  await page.locator('#stage').focus();
  await page.keyboard.down('Space');
  await page.keyboard.up('Space');
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('score: 10'), {}, { timeout: 15000 });
  await page.locator('#stop').click();
  await page.waitForFunction(() => (document.querySelector('#player-status')?.textContent ?? '').includes('停止'), {}, { timeout: 15000 });
  assert.deepEqual(diagnostics, []);
  console.log('PASS: Chrome persistent xyo runtime + costume SVG + keyboard events + stop');
} finally {
  await browser?.close();
  app.kill();
  await app.exited;
}
