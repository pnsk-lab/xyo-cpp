// xyo-cpp: lowerNativeWasm が生成したモジュールを実 WASM runtime で検証。
// Usage: node native_lower_check.mjs <add.wasm> <if.wasm> <mod.wasm> <round.wasm> <mathop.wasm> <int.wasm> <string.wasm> <letter.wasm> <contains.wasm> <timer.wasm> <days.wasm> <optimized-repeat.wasm> <repeat.wasm> <repeat-bail.wasm> <procedure.wasm> <procedure-default.wasm> <divzero.wasm> <foreach.wasm> <list-search.wasm> <list-search-dynamic.wasm> <list-replace.wasm> <parfor.wasm>
import { readFileSync } from 'node:fs';

if (process.argv.length !== 24) {
  console.error('usage: node native_lower_check.mjs <add.wasm> <if.wasm> <mod.wasm> <round.wasm> <mathop.wasm> <int.wasm> <string.wasm> <letter.wasm> <contains.wasm> <timer.wasm> <days.wasm> <optimized-repeat.wasm> <repeat.wasm> <repeat-bail.wasm> <procedure.wasm> <procedure-default.wasm> <divzero.wasm> <foreach.wasm> <list-search.wasm> <list-search-dynamic.wasm> <list-replace.wasm> <parfor.wasm>');
  process.exit(2);
}

const memory = new WebAssembly.Memory({ initial: 4 });
const view = new DataView(memory.buffer);
const SLOT_BASE = 1024;
const K_NAN = 0x7ff8000000000000n;
const K_FALSE = 0x7ff8000000000001n;
const K_TRUE = 0x7ff8000000000002n;
const K_EMPTY = 0x7ff8000000000003n;
const K_UNDEFINED = 0x7ff8000000000004n;

function writeF64(index, value) {
  view.setFloat64(SLOT_BASE + index * 8, value, true);
}
function readF64(index) {
  return view.getFloat64(SLOT_BASE + index * 8, true);
}
function writeBits(index, bits) {
  view.setBigUint64(SLOT_BASE + index * 8, BigInt(bits), true);
}
function readBits(index) {
  return view.getBigUint64(SLOT_BASE + index * 8, true);
}
function f64Bits(value) {
  const b = new ArrayBuffer(8);
  const d = new DataView(b);
  d.setFloat64(0, value, true);
  return d.getBigUint64(0, true);
}
function bitsToF64(bits) {
  const b = new ArrayBuffer(8);
  const d = new DataView(b);
  d.setBigUint64(0, BigInt(bits), true);
  return d.getFloat64(0, true);
}
const mockStrings = new Map();
let nextMockString = 1;
function makeMockString(text) {
  const bits = 0x7ffa000000000000n + BigInt(nextMockString++);
  mockStrings.set(bits, text);
  return bits;
}
function taggedNumberBits(bits) {
  if (bits === K_NAN) return NaN;
  if (bits === K_TRUE) return 1;
  if (bits === K_FALSE || bits === K_EMPTY || bits === K_UNDEFINED) return 0;
  const high = (bits >> 48n) & 0xfff8n;
  if (high !== 0x7ff8n) return bitsToF64(bits);
  throw new Error(`unsupported tagged value in Node harness: ${bits.toString(16)}`);
}
function mockText(bits) {
  if (bits === K_EMPTY) return '';
  if (mockStrings.has(bits)) return mockStrings.get(bits);
  return String(taggedNumberBits(bits));
}

function taggedNumberAt(address) {
  const bits = view.getBigUint64(Number(address), true);
  if (bits === K_NAN) return NaN;
  if (bits === K_TRUE) return 1;
  if (bits === K_FALSE || bits === K_EMPTY || bits === K_UNDEFINED) return 0;
  const high = (bits >> 48n) & 0xfff8n;
  if (high !== 0x7ff8n) return bitsToF64(bits);
  throw new Error(`unsupported tagged value in Node harness: ${bits.toString(16)}`);
}

// Minimal transactional-list mock used by the direct list-access fixtures.
// The fixture has one scalar slot, so the four descriptor words start at
// slot byte offset (1 + 3) * 8 = 32. Backing Values live at byte 4096.
const LIST_BASE = 4096;
const LIST_DESC = SLOT_BASE + 32;
let mockListLength = 0;
const mockListStrings = new Map();
let nextMockListString = 1;
function makeMockListString(text) {
  const bits = 0x7ff9000000000000n + BigInt(nextMockListString++);
  mockListStrings.set(bits, text);
  return bits;
}
function listNumber(bits) {
  const high = (bits >> 48n) & 0xfff8n;
  if (high !== 0x7ff8n || bits === K_NAN) return bitsToF64(bits);
  if (mockListStrings.has(bits)) return Number(mockListStrings.get(bits));
  if (bits === K_TRUE) return 1;
  if (bits === K_FALSE || bits === K_EMPTY || bits === K_UNDEFINED) return 0;
  return NaN;
}
function writeMockList(entries, flags) {
  mockListLength = entries.length;
  for (let i = 0; i < entries.length; ++i) {
    const v = entries[i];
    writeBitsAbsolute(LIST_BASE + i * 8,
      typeof v === 'bigint' ? v : f64Bits(v));
  }
  writeBitsAbsolute(LIST_DESC, BigInt(flags));
  writeBitsAbsolute(LIST_DESC + 8, BigInt(entries.length));
  writeBitsAbsolute(LIST_DESC + 16, BigInt(LIST_BASE));
  writeBitsAbsolute(LIST_DESC + 24, 1n);
}
function writeBitsAbsolute(address, bits) {
  view.setBigUint64(address, BigInt(bits), true);
}
function readBitsAbsolute(address) {
  return view.getBigUint64(address, true);
}

// env.h の numeric subset互換。0=success。heap-string parser だけは C++ GC
// オブジェクトを参照するため Node harness では再現しない（今回の fixture
// では実行しない）。
function host(id, address, mode) {
  const a = Number(address);
  try {
    if (id === 23) {
      const index = Math.floor(taggedNumberAt(a));
      if (index < 1 || index > mockListLength) return -1;
      const bits = readBitsAbsolute(LIST_BASE + (index - 1) * 8);
      view.setBigUint64(a, bits, true);
      return 0;
    }
    if (id === 24 || id === 25) {
      const needle = view.getBigUint64(a, true);
      const needleNumber = listNumber(needle);
      let hit = 0;
      for (let i = 0; i < mockListLength; ++i) {
        const entry = readBitsAbsolute(LIST_BASE + i * 8);
        const entryNumber = listNumber(entry);
        if (!Number.isNaN(entryNumber) && !Number.isNaN(needleNumber) &&
            entryNumber === needleNumber) {
          hit = i + 1;
          break;
        }
      }
      view.setFloat64(a, id === 24 ? (hit ? 1 : 0) : hit, true);
      return 0;
    }
    if (id === 8) {
      const index = Math.floor(taggedNumberAt(a));
      if (index < 1 || index > mockListLength) return -1;
      const bits = view.getBigUint64(a + 8, true);
      writeBitsAbsolute(LIST_BASE + (index - 1) * 8, bits);
      return 0;
    }
    if (id === 13) {
      mockListLength = 0;
      return 0;
    }
    if (id === 43) {
      const trip = Math.floor(view.getFloat64(a, true));
      const base = mockListLength;
      mockListLength = base + trip;
      view.setBigUint64(a, BigInt(LIST_BASE), true);
      view.setBigUint64(a + 8, BigInt(base), true);
      return 0;
    }
    if (id === 15 || id === 27) {
      view.setFloat64(a, id === 27 ? 42 : 123, true);
      return 0;
    }
    if (id === 3) {
      const n = view.getFloat64(a, true);
      const m = view.getFloat64(a + 8, true);
      let r = n % m;
      if (r / m < 0) r += m;
      view.setFloat64(a, r, true);
      return 0;
    }
    if (id === 4) {
      const x = view.getFloat64(a, true);
      const deg = Math.PI / 180;
      const table = [
        Math.abs, Math.floor, Math.ceil, Math.sqrt,
        (v) => Math.round(Math.sin(v * deg) * 1e10) / 1e10,
        (v) => Math.round(Math.cos(v * deg) * 1e10) / 1e10,
        Math.tan, Math.asin, Math.acos, Math.atan,
        Math.log, Math.log10, Math.exp, (v) => 10 ** v,
      ];
      if (mode < 0 || mode >= table.length) return -1;
      view.setFloat64(a, table[mode](x), true);
      return 0;
    }
    if (id === 17) {
      const lhs = taggedNumberAt(a);
      const rhs = taggedNumberAt(a + 8);
      const order = lhs < rhs ? -1 : lhs > rhs ? 1 : lhs === rhs ? 0 : NaN;
      const out = mode === 0 ? order < 0 : mode === 1 ? order > 0 : order === 0;
      view.setFloat64(a, out ? 1 : 0, true);
      return 0;
    }
    if (id === 18) {
      const text = mockText(view.getBigUint64(a, true)) +
        mockText(view.getBigUint64(a + 8, true));
      view.setBigUint64(a, makeMockString(text), true);
      return 0;
    }
    if (id === 19) {
      const index = taggedNumberAt(a);
      const text = mockText(view.getBigUint64(a + 8, true));
      const i = Math.floor(index) - 1;
      const out = i >= 0 && i < text.length ? text[i] : '';
      view.setBigUint64(a, out ? makeMockString(out) : K_EMPTY, true);
      return 0;
    }
    if (id === 16) {
      const text = mockText(view.getBigUint64(a, true));
      view.setFloat64(a, text.length, true);
      return 0;
    }
    if (id === 20) {
      const haystack = mockText(view.getBigUint64(a, true));
      const needle = mockText(view.getBigUint64(a + 8, true));
      view.setFloat64(a, haystack.includes(needle) ? 1 : 0, true);
      return 0;
    }
    if (id === 22) {
      const value = taggedNumberAt(a);
      view.setFloat64(a, value !== 0 && !Number.isNaN(value) ? 1 : 0, true);
      return 0;
    }
    if (id === 41) {
      const bits = view.getBigUint64(a, true);
      const value = taggedNumberAt(a);
      const bound = 1073741824;
      const negativeZero = bits === 0x8000000000000000n;
      const ok = Number.isFinite(value) && Math.trunc(value) === value &&
        !negativeZero && (mode ? value >= 0 && value <= bound
                               : Math.abs(value) <= bound);
      view.setFloat64(a, ok ? 1 : 0, true);
      return 0;
    }
  } catch {
    return -1;
  }
  return -1;
}

async function instantiate(path) {
  const bytes = readFileSync(path);
  const { instance } = await WebAssembly.instantiate(bytes, {
    env: {
      memory,
      h: host,
      now: () => 123,
      mod: (lhs, rhs) => {
        let r = lhs % rhs;
        if (r / rhs < 0) r += rhs;
        return r;
      },
      mathop: (op, value) => op === 3 ? Math.sqrt(value) : NaN,
    },
  });
  return { instance, bytes };
}

function invoke(instance, initialBits) {
  writeBits(0, initialBits);
  const status = instance.exports.f(SLOT_BASE) | 0;
  return { status, bits: readBits(0), number: readF64(0) };
}

let failures = 0;
function check(name, condition, detail) {
  if (!condition) {
    ++failures;
    console.error(`FAIL ${name}${detail ? `: ${detail}` : ''}`);
  } else {
    console.log(`PASS ${name}`);
  }
}
function expectRun(name, instance, initial, expectedStatus, expectedNumber) {
  const result = invoke(instance, f64Bits(initial));
  check(`${name} status`, result.status === expectedStatus,
        `got ${result.status}`);
  check(`${name} result`, Object.is(result.number, expectedNumber) ||
        result.number === expectedNumber,
        `got ${result.number}`);
}

const [addPath, ifPath, modPath, roundPath, mathopPath, intPath, stringPath, letterPath, containsPath, timerPath, daysPath, optimizedRepeatPath, repeatPath, repeatBailPath, procedurePath, procedureDefaultPath, divzeroPath, foreachPath, listSearchPath, listSearchDynamicPath, listReplacePath, parforPath] = process.argv.slice(2);

const add = await instantiate(addPath);
expectRun('add negative scalar', add.instance, -2.5, 0, 0);
expectRun('add positive scalar', add.instance, 4, 0, 6.5);

const branch = await instantiate(ifPath);
expectRun('if else arm', branch.instance, -1, 0, 20);
expectRun('if then arm', branch.instance, 3, 0, 10);

const mod = await instantiate(modPath);
expectRun('scratch modulo', mod.instance, -7, 0, 3);
expectRun('scratch modulo negative zero', mod.instance, -10, 0, -0);
expectRun('scratch modulo positive zero', mod.instance, 10, 0, 0);

const round = await instantiate(roundPath);
expectRun('round positive half', round.instance, 2.5, 0, 3);
expectRun('round negative half', round.instance, -2.5, 0, -2);
expectRun('round just below half', round.instance, 0.49999999999999994, 0, 0);

const mathop = await instantiate(mathopPath);
expectRun('mathop direct host import', mathop.instance, 4, 0, 2);

const integer = await instantiate(intPath);
expectRun('integer floor modulo', integer.instance, 0, 0, 3);

const string = await instantiate(stringPath);
expectRun('string join length', string.instance, 12, 0, 2);

const letter = await instantiate(letterPath);
expectRun('letterof host ordering', letter.instance, 123, 0, 1);

const contains = await instantiate(containsPath);
expectRun('string contains branch', contains.instance, 123, 0, 1);

const timer = await instantiate(timerPath);
expectRun('timer host read', timer.instance, 0, 0, 42);

const days = await instantiate(daysPath);
expectRun('days2000 direct host import', days.instance, 0, 0, 123);

const parfor = await instantiate(parforPath);
writeMockList([], 3);
writeF64(0, 0);
{
  const result = invoke(parfor.instance, f64Bits(0));
  check('parfor indexed append status', result.status === 0,
        `got ${result.status}`);
  let ok = mockListLength === 1000;
  for (let i = 0; ok && i < 1000; ++i)
    ok = readBitsAbsolute(LIST_BASE + i * 8) === f64Bits(i);
  check('parfor indexed append contents', ok,
        `len=${mockListLength} first=${bitsToF64(readBitsAbsolute(LIST_BASE))}`);
  check('parfor final counter', readF64(0) === 1000,
        `got ${readF64(0)}`);
}

const optimizedRepeat = await instantiate(optimizedRepeatPath);
expectRun('optimized integer repeat', optimizedRepeat.instance, 0, 0, 15);
expectRun('optimized float fallback repeat', optimizedRepeat.instance, 2.3, 0, 17.3);

const repeat = await instantiate(repeatPath);
expectRun('warp repeat', repeat.instance, 0, 0, 15);

const repeatBail = await instantiate(repeatBailPath);
const bail = invoke(repeatBail.instance, f64Bits(123));
check('repeat fuel rollback status', bail.status === 1, `got ${bail.status}`);
// slots は host 側 commit 前の speculative buffer なので、失敗時に中身が
// 初期値へ戻る必要はない。実際の rollback は authoritative Target variable
// を読む executeHot 側が行う。ここでは status のみを検査する。

const procedure = await instantiate(procedurePath);
writeBits(3, f64Bits(5));
{
  const status = procedure.instance.exports.f(SLOT_BASE) | 0;
  check('direct recursive warp procedure call status', status === 0, `status=${status}`);
  check('direct recursive warp procedure call result', readF64(0) === 5, `result=${readF64(0)}`);
}

const procedureDefault = await instantiate(procedureDefaultPath);
{
  const status = procedureDefault.instance.exports.f(SLOT_BASE) | 0;
  check('default procedure return status', status === 0, `status=${status}`);
  check('default procedure return is empty string', readBits(0) === K_EMPTY,
    `bits=${readBits(0).toString(16)}`);
}

const divzero = await instantiate(divzeroPath);
expectRun('zero division preserves NaN', divzero.instance, 0, 0, NaN);

const foreach = await instantiate(foreachPath);
expectRun('for-each induction variable commits', foreach.instance, 0, 0, 3);

const listSearch = await instantiate(listSearchPath);
writeMockList([1, 2, 3], 1);
expectRun('direct numeric list search', listSearch.instance, 0, 0, 2);
const listSearchDynamic = await instantiate(listSearchDynamicPath);
writeMockList([makeMockListString('1'), makeMockListString('2'), 3], 1);
expectRun('tagged list search host fallback', listSearchDynamic.instance, 2, 0, 2);

const listReplace = await instantiate(listReplacePath);
writeMockList([1, 2, 3], 3);
expectRun('direct speculative list replace readback', listReplace.instance, 0, 0, 7);
check('direct speculative list replace backing',
      readBitsAbsolute(LIST_BASE + 8) === f64Bits(7),
      `bits=${readBitsAbsolute(LIST_BASE + 8).toString(16)}`);

console.log(`native_lower_check: ${failures} failures`);
process.exit(failures ? 1 : 0);
