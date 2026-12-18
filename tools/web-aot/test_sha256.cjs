'use strict';
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const sha256 = require('./sha256.js');
const reference = bytes => crypto.createHash('sha256').update(bytes).digest('hex');
(async () => {
  const vectors = [
    ['', 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855'],
    ['abc', 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'],
    ['abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq',
      '248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1'],
    ['a'.repeat(1000000), 'cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0'],
  ];
  for (const [text, hash] of vectors) {
    const bytes = Buffer.from(text);
    assert.equal(sha256.fallback(bytes), hash);
    assert.equal(await sha256(bytes), hash);
  }
  // Padding boundaries, offsets/non-byte views, binary NUL/high bits, and
  // sufficiently large inputs to span many schedule/compression blocks.
  let cases = 0;
  for (const size of [...Array.from({length: 140}, (_, i) => i), 255,256,511,512,1023,1024,65535,1048576,8388608]) {
    const storage = crypto.randomBytes(size + 16);
    const bytes = storage.subarray(7, 7 + size);
    assert.equal(sha256.fallback(bytes), reference(bytes), 'size=' + size);
    assert.equal(await sha256(bytes), reference(bytes));
    ++cases;
  }
  const words = new Uint32Array([0, 0xffffffff, 0x12345678]);
  assert.equal(sha256.fallback(words), reference(Buffer.from(words.buffer)));
  assert.equal(sha256.fallback(new DataView(words.buffer, 4, 4)), reference(Buffer.from(words.buffer, 4, 4)));
  assert.throws(() => sha256.fallback('not bytes'), TypeError);
  const source = fs.readFileSync(path.join(__dirname, 'sha256.js'), 'utf8');
  for (const unavailable of [undefined, {}, {subtle: undefined}]) {
    const context = {crypto: unavailable, Uint8Array, Uint32Array, ArrayBuffer, DataView, module: {exports: {}}};
    vm.runInNewContext(source, context);
    assert.equal(await context.module.exports(Buffer.from('abc')), vectors[1][1]);
  }
  let nativeCalls = 0;
  const context = {crypto: {subtle: {async digest(name, bytes) {
    ++nativeCalls; assert.equal(name, 'SHA-256');
    return crypto.createHash('sha256').update(bytes).digest();
  }}}, Uint8Array, Uint32Array, ArrayBuffer, DataView, module: {exports: {}}};
  vm.runInNewContext(source, context);
  assert.equal(await context.module.exports(Buffer.from('abc')), vectors[1][1]);
  assert.equal(nativeCalls, 1);
  console.log(`PASS: SHA-256 known vectors, ${cases} differential lengths, typed views, Web Crypto present/absent`);
})().catch(error => { console.error(error); process.exitCode = 1; });
