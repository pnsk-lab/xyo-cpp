// Real generated-app smoke test. No compiler service is used by the browser.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const http = require('node:http');
const path = require('node:path');
const {chromium} = require('../../web/llvm-jit/node_modules/playwright-core');

(async () => {
  const root = path.resolve(process.argv[2] || '.xyo-web-aot/demo');
  const noWebCrypto = process.argv.includes('--no-webcrypto');
  const insecureOrigin = process.argv.includes('--http-origin');
  const requests = [];
  const server = http.createServer(async (req, res) => {
    const relative = new URL(req.url, 'http://localhost').pathname;
    requests.push(relative);
    const filename = path.resolve(root, '.' + (relative === '/' ? '/index.html' : relative));
    if (!filename.startsWith(root + path.sep)) { res.writeHead(403).end(); return; }
    try {
      const data = await fs.readFile(filename);
      const type = {'.wasm': 'application/wasm', '.js': 'text/javascript', '.html': 'text/html', '.json': 'application/json'}[path.extname(filename)] || 'application/octet-stream';
      res.writeHead(200, {'Content-Type': type}).end(data);
    } catch { res.writeHead(404).end(); }
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  let browser;
  try {
    browser = await chromium.launch({executablePath: process.env.CHROME_PATH || '/usr/bin/google-chrome-stable',
      headless: true, args: ['--no-sandbox', '--disable-dev-shm-usage',
        ...(insecureOrigin ? ['--host-resolver-rules=MAP xyo-web-aot.invalid 127.0.0.1', '--no-proxy-server'] : [])]});
    const context = await browser.newContext();
    if (noWebCrypto) await context.addInitScript(() => {
      Object.defineProperty(globalThis.crypto, 'subtle', {value: undefined, configurable: true});
    });
    const origin = 'http://' + (insecureOrigin ? 'xyo-web-aot.invalid' : '127.0.0.1') + ':' + server.address().port;
    const page = await context.newPage();
    const logs = [], errors = [];
    page.on('console', msg => logs.push(msg.text()));
    page.on('pageerror', error => errors.push(String(error)));
    await page.addInitScript(() => {
      window.xyoTestLines = [];
      const log = console.log;
      console.log = (...args) => { window.xyoTestLines.push(args.join(' ')); log(...args); };
    });
    await page.goto(origin + '/');
    if (noWebCrypto || insecureOrigin)
      assert.equal(await page.evaluate(() => typeof globalThis.crypto?.subtle?.digest), 'undefined');
    if (insecureOrigin) assert.equal(await page.evaluate(() => window.isSecureContext), false);
    await page.waitForFunction(() => !document.getElementById('start').disabled ||
      document.getElementById('status').textContent.startsWith('起動失敗'), null, {timeout: 30000});
    assert.equal(await page.locator('#start').isEnabled(), true, (await page.locator('#status').textContent()) + '\n' + logs.join('\n'));
    assert.equal(await page.evaluate(() => window.xyoAot.report.mode), 'full-aot');
    assert.equal(await page.evaluate(() => window.xyoAot.report.fallbackScripts), 0);
    await page.evaluate(() => {
      const m = window.xyoAot.module;
      m.ENV.XYO_EXIT_FRAMES = '12';
      const callMain = m.callMain;
      m.callMain = args => callMain([...args, '--print-list', 'output']);
    });
    await page.locator('#start').click();
    try {
      await page.waitForFunction(() => window.xyoTestLines.includes('fallback-ok'), null, {timeout: 20000});
    } catch (error) {
      console.error('Browser logs:\n' + logs.join('\n'));
      console.error('Page errors:\n' + errors.join('\n'));
      console.error('Status:', await page.locator('#status').textContent());
      throw error;
    }
    assert.ok(logs.some(line => line === '42'), logs.join('\n'));
    assert.ok(logs.some(line => line.includes('xyo-web-aot: loaded full')), logs.join('\n'));
    assert.deepEqual(errors, [], errors.join('\n'));
    assert.ok(!requests.some(url => /compiler|llvm|lld/.test(url)), requests.join('\n'));
    await page.screenshot({path: path.join(root, 'browser-test.png')});
    const tampered = await context.newPage();
    await tampered.route('**/project.sb3', async route => {
      const original = await fs.readFile(path.join(root, 'project.sb3'));
      await route.fulfill({body: Buffer.concat([original, Buffer.from([0])])});
    });
    await tampered.goto(origin + '/');
    await tampered.waitForFunction(() => document.getElementById('status').textContent.startsWith('起動失敗'));
    assert.equal(await tampered.locator('#start').isEnabled(), false);
    assert.ok((await tampered.locator('#status').textContent()).includes('整合性'));
    console.log('PASS: generated full-AOT app, loop=42, compiled effect continuation, SDL canvas; interpreter trap enabled; no compiler requests; tampered assets rejected; SHA256=' + (noWebCrypto || insecureOrigin ? 'JS fallback' : 'Web Crypto') + '; origin=' + origin);
  } finally {
    if (browser) await browser.close();
    await new Promise(resolve => server.close(resolve));
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
