import { chromium } from 'playwright-core';
import { strict as assert } from 'node:assert';
import { existsSync } from 'node:fs';
import { zipSync, strToU8 } from 'fflate';

const mutation = {
  tagName: 'mutation', children: [], proccode: 'fill %s',
  argumentids: '["argN"]', argumentnames: '["n"]', argumentdefaults: '["0"]', warp: 'true',
};
const blocks: Record<string, Record<string, unknown>> = {
  hat: { opcode: 'event_whenflagclicked', next: 'call', parent: null, inputs: {}, fields: {}, topLevel: true, x: 0, y: 0 },
  call: { opcode: 'procedures_call', next: null, parent: 'hat', inputs: { argN: [1, 'argn'] }, fields: {}, mutation },
  argn: { opcode: 'math_number', next: null, parent: 'call', inputs: {}, fields: { NUM: [2000, null] }, shadow: true },
  def: { opcode: 'procedures_definition', next: 'loop', parent: null, inputs: { custom_block: [1, 'proto'] }, fields: {}, topLevel: true, x: 0, y: 400 },
  proto: { opcode: 'procedures_prototype', next: null, parent: 'def', inputs: { argN: [1, 'argn2'] }, fields: {}, shadow: true, mutation },
  argn2: { opcode: 'argument_reporter_string_number', next: null, parent: 'proto', inputs: {}, fields: { VALUE: ['n', null] }, shadow: true },
  loop: { opcode: 'control_repeat', next: null, parent: 'def', inputs: { TIMES: [1, [4, '100']], SUBSTACK: [2, 'chg'] }, fields: {} },
  chg: { opcode: 'data_changevariableby', next: 'pu', parent: 'loop', inputs: { VALUE: [1, [4, '1']] }, fields: { VARIABLE: ['i', 'vi'] } },
  pu: { opcode: 'pen_penUp', next: 'sx0', parent: 'chg', inputs: {}, fields: {} },
  sx0: { opcode: 'motion_setx', next: 'pd', parent: 'pu', inputs: { X: [1, [4, '0']] }, fields: {} },
  pd: { opcode: 'pen_penDown', next: 'sx', parent: 'sx0', inputs: {}, fields: {} },
  sx: { opcode: 'motion_setx', next: null, parent: 'pd', inputs: { X: [2, 'xv', [4, '0']] }, fields: {} },
  xv: { opcode: 'data_variable', next: null, parent: 'sx', inputs: {}, fields: { VARIABLE: ['i', 'vi'] } },
};
const sb3 = zipSync({ 'project.json': strToU8(JSON.stringify({
  targets: [
    { isStage: true, name: 'Stage', variables: {}, lists: {}, broadcasts: {}, blocks: {}, costumes: [], sounds: [], layerOrder: 0 },
    { isStage: false, name: 'S', variables: { vi: ['i', 0] }, lists: {}, broadcasts: {}, blocks, costumes: [], sounds: [],
      x: 0, y: 0, direction: 90, size: 100, visible: false, layerOrder: 1, rotationStyle: 'all around' },
  ], monitors: [], extensions: ['pen'], meta: { semver: '3.0.0' },
})) });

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

const app = Bun.spawn(['bun', 'node_modules/vite/bin/vite.js', '--host', '127.0.0.1', '--port', '53991', '--strictPort'], {
  cwd: new URL('..', import.meta.url).pathname, stdout: 'pipe', stderr: 'pipe',
});
let browser: Awaited<ReturnType<typeof chromium.launch>> | undefined;
try {
  for (let i = 0; i < 100; i++) {
    try { if ((await fetch('http://127.0.0.1:53991/')).ok) break; } catch {}
    await Bun.sleep(100);
    if (i === 99) throw Error('Vite did not start');
  }
  const webgpuEnabled = process.env.XYO_DISABLE_WEBGPU !== '1';
  browser = await chromium.launch({
    executablePath: existsSync('/usr/bin/google-chrome-stable') ? '/usr/bin/google-chrome-stable' : '/home/ubuntu/.local/bin/google-chrome',
    headless: true,
    args: webgpuEnabled
      ? ['--no-sandbox', '--disable-dev-shm-usage', '--enable-unsafe-webgpu', '--use-webgpu-adapter=swiftshader']
      : ['--no-sandbox', '--disable-dev-shm-usage'],
  });
  const page = await browser.newPage();
  const logs: string[] = [];
  page.on('console', m => logs.push(m.type() + ': ' + m.text()));
  page.on('pageerror', e => logs.push('pageerror: ' + e.message));
  await page.goto('http://127.0.0.1:53991/?gpuTrace=1&validateWebgpu=1');
  await page.locator('#project').setInputFiles({
    name: 'gpu-pen-e2e.sb3', mimeType: 'application/zip', buffer: Buffer.from(sb3),
  });
  await page.locator('#play').click();
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('i: 100'), {}, { timeout: 60000 });
  await page.waitForFunction(() => (document.querySelector('#player-status')?.textContent ?? '').includes('SDL renderer'), {}, { timeout: 15000 });
  const framePixels = await page.evaluate(() =>
    (window as unknown as { __xyoPlayerProbeFrame?: () => Promise<Uint8Array | undefined> })
      .__xyoPlayerProbeFrame?.());
  assert.ok(framePixels, 'authoritative SDL frame capture missing');
  const bluePositions: string[] = [];
  for (let y = 176; y <= 184; ++y) {
    for (let x = 245; x <= 335; ++x) {
      const offset = (y * 480 + x) * 4;
      if (framePixels[offset + 2]! >= 200 && framePixels[offset]! < 80 && framePixels[offset + 1]! < 80)
        bluePositions.push(x + ',' + y);
    }
  }
  assert.ok(bluePositions.length > 0,
    `default blue pen stroke missing from authoritative SDL frame\n${logs.join("\n")}`);
  if (webgpuEnabled) {
    assert.equal(await page.locator('#stage').getAttribute('data-composition-mismatches'), '0',
      'WebGPU composition readback differed from authoritative SDL pixels');
  } else {
    const pixel = await stagePixel(page, 270, 180);
    assert.ok(pixel[2]! >= 200 && pixel[0]! < 80 && pixel[1]! < 80, `default blue GPU pen stroke missing: ${pixel}`);
  }
  if (webgpuEnabled)
    assert.ok(logs.some(line => line.includes('xyo gpu js dispatch complete lanes=100')), logs.join('\n'));
  else
    assert.ok(!logs.some(line => line.includes('xyo gpu js dispatch complete lanes=100')), logs.join('\n'));
  assert.ok(!logs.some(line => line.startsWith('pageerror:')), logs.join('\n'));
  console.log(webgpuEnabled
    ? 'PASS: Chrome WebGPU warp repeat -> default blue pen stroke + variable writeback'
    : 'PASS: Chrome no-WebGPU exact CPU fallback -> default blue pen stroke + variable writeback');
} finally {
  await browser?.close();
  app.kill(); await app.exited;
}
