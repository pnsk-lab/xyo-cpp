import { chromium } from 'playwright-core';
import { strict as assert } from 'node:assert';
import { existsSync } from 'node:fs';
import { zipSync, strToU8 } from 'fflate';

const blocks = {
  hat: { opcode: 'event_whenflagclicked', topLevel: true, parent: null, next: 'ask', inputs: {}, fields: {}, x: 0, y: 0 },
  ask: { opcode: 'sensing_askandwait', parent: 'hat', next: 'set', inputs: { QUESTION: [1, [10, 'name?']] }, fields: {} },
  set: { opcode: 'data_setvariableto', parent: 'ask', next: null,
    inputs: { VALUE: [3, 'ans', [4, '']] }, fields: { VARIABLE: ['answer', 'answer'] } },
  ans: { opcode: 'sensing_answer', parent: 'set', next: null, inputs: {}, fields: {} },
};
const sb3 = zipSync({ 'project.json': strToU8(JSON.stringify({
  targets: [{ isStage: true, name: 'Stage', variables: { answer: ['answer', ''] }, lists: {}, broadcasts: {}, blocks,
    costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0 }],
  monitors: [], extensions: [], meta: { semver: '3.0.0' },
})) });
const app = Bun.spawn(['bun', 'node_modules/vite/bin/vite.js', '--host', '127.0.0.1', '--port', '53992', '--strictPort'], {
  cwd: new URL('..', import.meta.url).pathname, stdout: 'pipe', stderr: 'pipe',
});
let browser: Awaited<ReturnType<typeof chromium.launch>> | undefined;
try {
  for (let i = 0; i < 100; ++i) {
    try { if ((await fetch('http://127.0.0.1:53992/')).ok) break; } catch {}
    await Bun.sleep(100);
    if (i === 99) throw Error('Vite did not start');
  }
  browser = await chromium.launch({
    executablePath: existsSync('/usr/bin/google-chrome-stable') ? '/usr/bin/google-chrome-stable' : '/home/ubuntu/.local/bin/google-chrome',
    headless: true,
    args: ['--no-sandbox', '--disable-dev-shm-usage'],
  });
  const page = await browser.newPage();
  const errors: string[] = [];
  page.on('pageerror', e => errors.push(e.message));
  await page.goto('http://127.0.0.1:53992/');
  await page.locator('#project').setInputFiles({
    name: 'ask-e2e.sb3', mimeType: 'application/zip', buffer: Buffer.from(sb3),
  });
  await page.locator('#play').click();
  await page.waitForSelector('#ask-form:not([hidden])', { timeout: 60000 });
  assert.equal(await page.locator('#ask-question').textContent(), 'name?');
  await page.locator('#ask-answer').fill('xyo');
  await page.locator('#ask-form button[type="submit"]').click();
  await page.waitForFunction(() => (document.querySelector('#player-vars')?.textContent ?? '').includes('answer: xyo'), {}, { timeout: 30000 });
  assert.deepEqual(errors, []);
  console.log('PASS: Chrome ask-and-wait form -> emitAnswer -> interpreter continuation');
} finally {
  await browser?.close();
  app.kill(); await app.exited;
}
