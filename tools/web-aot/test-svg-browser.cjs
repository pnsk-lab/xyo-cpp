// Actual browser-native SVG rasterization AND the SDL canvas consumer.
// Usage: node tools/web-aot/test-svg-browser.cjs <generated-svg-app-directory>
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const http = require('node:http');
const path = require('node:path');
const {chromium} = require('../../web/llvm-jit/node_modules/playwright-core');

(async () => {
  const root = path.resolve(process.argv[2] || '.xyo-web-aot/svg-text-app');
  const insecureOrigin = process.argv.includes('--http-origin');
  const requests = [];
  const server = http.createServer(async (req, res) => {
    const relative = new URL(req.url, 'http://localhost').pathname;
    requests.push(relative);
    const filename = path.resolve(root, '.' + (relative === '/' ? '/index.html' : relative));
    if (!filename.startsWith(root + path.sep)) { res.writeHead(403).end(); return; }
    try {
      const data = await fs.readFile(filename);
      const type = {'.wasm': 'application/wasm', '.js': 'text/javascript',
        '.html': 'text/html', '.json': 'application/json'}[path.extname(filename)] || 'application/octet-stream';
      res.writeHead(200, {'Content-Type': type}).end(data);
    } catch { res.writeHead(404).end(); }
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  let browser;
  try {
    browser = await chromium.launch({executablePath: process.env.CHROME_PATH || '/usr/bin/google-chrome-stable',
      headless: true, args: ['--no-sandbox', '--disable-dev-shm-usage',
        ...(insecureOrigin ? ['--host-resolver-rules=MAP xyo-web-aot.invalid 127.0.0.1', '--no-proxy-server'] : [])]});
    const context = await browser.newContext({viewport: {width: 1280, height: 1000}});
    const page = await context.newPage();
    const logs = [], errors = [];
    page.on('console', msg => logs.push(msg.text()));
    page.on('pageerror', error => errors.push(String(error)));
    await page.addInitScript(() => {
      window.xyoSvgTestLines = [];
      const log = console.log;
      console.log = (...args) => { window.xyoSvgTestLines.push(args.join(' ')); log(...args); };
      // Reused for both cached SVG pixels and the actual captured SDL image.
      window.xyoSvgTestCountColors = (pixels, width, height) => {
        const count = {red: 0, blue: 0, green: 0};
        // The flag/stop UI lives on the right; it must not satisfy this test.
        const right = Math.floor(width * 0.65);
        for (let y = 0; y < height; ++y) for (let x = 0; x < right; ++x) {
          const offset = (y * width + x) * 4;
          const r = pixels[offset], g = pixels[offset + 1], b = pixels[offset + 2];
          if (pixels[offset + 3] < 100) continue;
          if (r > 100 && g < 100 && b < 100 && r > 1.8 * g && r > 1.8 * b) ++count.red;
          if (b > 100 && r < 100 && g < 100 && b > 1.8 * r && b > 1.8 * g) ++count.blue;
          if (g > 75 && r < 100 && b < 100 && g > 1.5 * r && g > 1.5 * b) ++count.green;
        }
        return count;
      };
    });
    const origin = 'http://' + (insecureOrigin ? 'xyo-web-aot.invalid' : '127.0.0.1') + ':' + server.address().port;
    await page.goto(origin + '/');
    if (insecureOrigin) {
      assert.equal(await page.evaluate(() => window.isSecureContext), false);
      assert.equal(await page.evaluate(() => typeof globalThis.crypto?.subtle?.digest), 'undefined');
    }
    await page.waitForFunction(() => !document.getElementById('start').disabled ||
      document.getElementById('status').textContent.startsWith('起動失敗'), null, {timeout: 30000});
    assert.equal(await page.locator('#start').isEnabled(), true,
      (await page.locator('#status').textContent()) + '\n' + logs.join('\n'));
    const preparation = await page.evaluate(() => {
      const m = window.xyoAot.module;
      const bitmap = m.xyoSvgBitmaps['svg-text.svg'];
      return {summary: m.xyoSvgSummary,
        bitmap: bitmap && {width: bitmap.width, height: bitmap.height, scale: bitmap.scale,
          counts: window.xyoSvgTestCountColors(bitmap.pixels, bitmap.width, bitmap.height)}};
    });
    assert.ok(preparation.summary.ready > 0, JSON.stringify(preparation));
    assert.equal(preparation.bitmap.width, 960);
    assert.equal(preparation.bitmap.height, 720);
    for (const color of ['red', 'blue', 'green'])
      assert.ok(preparation.bitmap.counts[color] > 100, 'prepared SVG text ' + color + ': ' + JSON.stringify(preparation));
    await page.evaluate(() => {
      const m = window.xyoAot.module;
      const callMain = m.callMain;
      m.callMain = args => callMain([...args, '--print-list', 'output']);
    });
    await page.locator('#start').click();
    try {
      await page.waitForFunction(() => window.xyoSvgTestLines.includes('42'), null, {timeout: 20000});
    } catch (error) {
      console.error('Browser logs:\n' + logs.join('\n'));
      console.error('Page errors:\n' + errors.join('\n'));
      throw error;
    }
    // Capture the visible SDL canvas, not its prepared bitmap or a helper canvas.
    const bounds = await page.locator('#canvas').boundingBox();
    assert.ok(bounds && bounds.width > 0 && bounds.height > 0, 'SDL canvas is missing');
    const screenshotPath = path.join(root, 'svg-browser-test.png');
    const png = await page.screenshot({path: screenshotPath, clip: bounds});
    const captured = await page.evaluate(async base64 => {
      const image = new Image();
      image.src = 'data:image/png;base64,' + base64;
      await image.decode();
      const canvas = document.createElement('canvas');
      canvas.width = image.naturalWidth; canvas.height = image.naturalHeight;
      const ctx = canvas.getContext('2d', {willReadFrequently: true});
      ctx.drawImage(image, 0, 0);
      return {width: canvas.width, height: canvas.height,
        counts: window.xyoSvgTestCountColors(ctx.getImageData(0, 0, canvas.width, canvas.height).data,
          canvas.width, canvas.height)};
    }, png.toString('base64'));
    for (const color of ['red', 'blue', 'green'])
      assert.ok(captured.counts[color] > 100, 'actual SDL text ' + color + ': ' + JSON.stringify(captured));
    assert.deepEqual(errors, [], errors.join('\n'));
    assert.ok(logs.some(line => line.includes('xyo-web-aot: loaded full')), logs.join('\n'));
    assert.ok(!requests.some(url => /compiler|llvm|lld/.test(url)), requests.join('\n'));

    // Browser helper geometry/error cases, independent of SDL and the fixture.
    const helper = await page.evaluate(async () => {
      const module = {};
      const summary = await xyoPrepareSvgAssets(module, {version: 1, assets: [
        {name: 'offset.svg', source: '<svg xmlns="http://www.w3.org/2000/svg" viewBox="10 20 30 15"><rect x="10" y="20" width="30" height="15" fill="red"/></svg>', scale: 2},
        {name: 'fraction.svg', source: '<svg xmlns="http://www.w3.org/2000/svg" width="10.25" height="6.5" viewBox="0 0 10.25 6.5"><rect width="10.25" height="6.5" fill="#00ff00" opacity="0.5"/></svg>', scale: 2},
        {name: 'invalid.svg', source: '<svg><text malformed', scale: 2},
        {name: 'oversize.svg', source: '<svg xmlns="http://www.w3.org/2000/svg" width="9000" height="1"><rect width="9000" height="1"/></svg>', scale: 2},
        {name: 'dimensionless.svg', source: '<svg xmlns="http://www.w3.org/2000/svg"><rect width="20" height="20"/></svg>', scale: 2},
      ]});
      const offset = module.xyoSvgBitmaps['offset.svg'];
      const fraction = module.xyoSvgBitmaps['fraction.svg'];
      const center = (Math.floor(fraction.height / 2) * fraction.width + Math.floor(fraction.width / 2)) * 4;
      return {summary,
        offset: {width: offset.width, height: offset.height, scale: offset.scale,
          x: offset.viewBoxX, y: offset.viewBoxY, logicalWidth: offset.logicalWidth,
          logicalHeight: offset.logicalHeight, center: Array.from(offset.pixels.slice((15 * offset.width + 30) * 4, (15 * offset.width + 30) * 4 + 4))},
        fraction: {width: fraction.width, height: fraction.height,
          logicalWidth: fraction.logicalWidth, logicalHeight: fraction.logicalHeight,
          center: Array.from(fraction.pixels.slice(center, center + 4))},
        invalid: module.xyoSvgBitmaps['invalid.svg'].failed,
        oversize: module.xyoSvgBitmaps['oversize.svg'].failed,
        dimensionless: Object.hasOwn(module.xyoSvgBitmaps, 'dimensionless.svg')};
    });
    assert.deepEqual(helper.summary, {ready: 2, failed: 2, skipped: 1});
    assert.deepEqual({...helper.offset, center: undefined},
      {width: 60, height: 30, scale: 2, x: 10, y: 20, logicalWidth: 30, logicalHeight: 15, center: undefined});
    assert.ok(helper.offset.center[0] > 240 && helper.offset.center[1] < 10 && helper.offset.center[3] === 255);
    assert.equal(helper.fraction.width, 21);
    assert.equal(helper.fraction.height, 13);
    assert.equal(helper.fraction.logicalWidth, 10.25);
    assert.equal(helper.fraction.logicalHeight, 6.5);
    assert.ok(helper.fraction.center[1] > 240 && helper.fraction.center[0] < 10);
    assert.ok(Math.abs(helper.fraction.center[3] - 128) <= 1, JSON.stringify(helper));
    assert.equal(helper.invalid, true);
    assert.equal(helper.oversize, true);
    assert.equal(helper.dimensionless, false);

    // SVG is an isolated image, not active HTML: scripts and external image
    // requests must not execute while rasterizing an uploaded costume.
    let externalRequests = 0;
    await page.route('https://xyo-svg-external.invalid/**', route => {
      ++externalRequests;
      return route.abort();
    });
    const isolated = await page.evaluate(async () => {
      const module = {};
      const summary = await xyoPrepareSvgAssets(module, {version: 1, assets: [{
        name: 'isolated.svg', scale: 2,
        source: '<svg xmlns="http://www.w3.org/2000/svg" width="100" height="40" onload="parent.xyoSvgScriptRan=1"><script>parent.xyoSvgScriptRan=1</script><image href="https://xyo-svg-external.invalid/texture.png" width="10" height="10"/><text x="5" y="25">safe</text></svg>',
      }]});
      return {summary, executed: window.xyoSvgScriptRan};
    });
    assert.equal(isolated.summary.ready, 1);
    assert.equal(isolated.executed, undefined);
    assert.equal(externalRequests, 0);

    const tampered = await context.newPage();
    await tampered.route('**/svg.json', async route => {
      const original = await fs.readFile(path.join(root, 'svg.json'));
      await route.fulfill({body: Buffer.concat([original, Buffer.from([32])])});
    });
    await tampered.goto(origin + '/');
    await tampered.waitForFunction(() => document.getElementById('status').textContent.startsWith('起動失敗'));
    assert.equal(await tampered.locator('#start').isEnabled(), false);
    assert.ok((await tampered.locator('#status').textContent()).includes('整合性'));
    console.log('PASS SVG text/tspan/Japanese: actual SDL canvas ' + JSON.stringify(captured.counts) +
      '; AOT output42; geometry/opacity/invalid/oversize; svg.json tamper rejected; screenshot=' + screenshotPath);
  } finally {
    if (browser) await browser.close();
    await new Promise(resolve => server.close(resolve));
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
