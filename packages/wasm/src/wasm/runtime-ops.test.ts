import { describe, expect, test } from 'bun:test'
import { ValType, WasmModuleBuilder } from './encoder'
import { emitRuntimeOps } from './runtime-ops'
import {
  VAL_EMPTY_STR,
  VAL_FALSE,
  VAL_TRUE,
  WSTR_FLAG_CONS,
  WSTR_FLAG_LATIN1,
  WSTR_FLAG_NUM_CACHED,
  WSTR_NUM_NUMBER,
  WSTR_NUM_STATE_MASK,
  WSTR_NUM_STATE_SHIFT,
  WasmStaticStringPool,
  decodeNumberValue,
  decodeStrPtr,
  encodeBoolValue,
  encodeNumberValue,
  encodeStrPtrValue,
  isStringValue,
  readWStr,
  readWStrHeader,
  writeWStr,
  wstrByteSizeFor,
} from './value-abi'
import { compare, scratchMod, toNumber } from '../runtime/cast'

// ---------------------------------------------------------------------------
// Host-side value model (mirrors value-abi.ts).
// ---------------------------------------------------------------------------

const TABLE_BASE = 0
const POOL_BASE = 2048

const pool = new WasmStaticStringPool(POOL_BASE)

let memory!: WebAssembly.Memory
let heapTop = POOL_BASE + pool.byteLength

function view(): DataView {
  return new DataView(memory.buffer)
}

function hostAlloc(size: number): number {
  heapTop = (heapTop + 7) & ~7
  const ptr = heapTop
  heapTop += (size + 7) & ~7
  while (heapTop > memory.buffer.byteLength) memory.grow(1)
  return ptr
}

function writeNewWStr(s: string): number {
  const size = wstrByteSizeFor(s)
  const ptr = hostAlloc(size)
  const written = writeWStr(memory, ptr, s)
  if (written !== size) throw new Error('WStr size mismatch')
  return ptr
}

const numV = (x: number): bigint => encodeNumberValue(x)
const boolV = (b: boolean): bigint => encodeBoolValue(b)
const strV = (s: string): bigint => (s === '' ? VAL_EMPTY_STR : encodeStrPtrValue(writeNewWStr(s)))

function readValString(v: bigint): string {
  if (v === VAL_EMPTY_STR) return ''
  if (v === VAL_TRUE) return 'true'
  if (v === VAL_FALSE) return 'false'
  if (isStringValue(v)) return readWStr(memory, decodeStrPtr(v))
  return String(decodeNumberValue(v))
}

function strHeader(v: bigint): { ptr: number; len: number; flags: number } {
  if (!isStringValue(v) || v === VAL_EMPTY_STR) throw new Error('not a WStr value')
  const ptr = decodeStrPtr(v)
  const { len, flags } = readWStrHeader(memory, ptr)
  return { ptr, len, flags }
}

// Core helper implementations (host side of the imports).
function hostValToString(v: bigint): bigint {
  if (v === VAL_EMPTY_STR) return VAL_EMPTY_STR
  if (isStringValue(v)) return v
  if (v === VAL_TRUE || v === VAL_FALSE) {
    const s = v === VAL_TRUE ? 'true' : 'false'
    const pooled = pool.lookup(s)
    if (pooled) return pooled.value
    return strV(s)
  }
  const s = String(decodeNumberValue(v))
  if (s === '') return VAL_EMPTY_STR
  const pooled = pool.lookup(s)
  if (pooled) return pooled.value
  return strV(s)
}

function hostParseStrToNum(ptr: number): number {
  const d = view()
  const len = d.getUint32(ptr, true)
  const flags = d.getUint32(ptr + 4, true)
  const latin = (flags & WSTR_FLAG_LATIN1) !== 0
  void latin
  const s = readWStr(memory, ptr)
  let num: number
  let state: number
  if (len === 0 || s.trim() === '') {
    num = 0
    state = 3 // WSTR_NUM_WHITESPACE_ZERO
  } else {
    const n = Number(s)
    if (Number.isNaN(n)) {
      num = Number.NaN
      state = 2 // WSTR_NUM_NAN
    } else {
      num = n
      state = 1 // WSTR_NUM_NUMBER
    }
  }
  const newFlags = (flags & WSTR_FLAG_LATIN1) | WSTR_FLAG_NUM_CACHED | (state << WSTR_NUM_STATE_SHIFT)
  d.setUint32(ptr + 4, newFlags, true)
  d.setFloat64(ptr + 8, num, true)
  return num
}

function hostValToNumber(v: bigint): number {
  if (v === VAL_EMPTY_STR) return 0
  if (v === VAL_TRUE) return 1
  if (v === VAL_FALSE) return 0
  if (isStringValue(v)) {
    const ptr = decodeStrPtr(v)
    const d = view()
    const flags = d.getUint32(ptr + 4, true)
    if ((flags & WSTR_FLAG_NUM_CACHED) !== 0) {
      const cached = d.getFloat64(ptr + 8, true)
      return Number.isNaN(cached) ? 0 : cached
    }
    const n = hostParseStrToNum(ptr)
    return Number.isNaN(n) ? 0 : n
  }
  const f = decodeNumberValue(v)
  return Number.isNaN(f) ? 0 : f
}

// ---------------------------------------------------------------------------
// Module setup: real WASM module, real memories, real calls.
// ---------------------------------------------------------------------------

interface Api {
  strFlatten: (ptr: number) => number
  strConcat: (a: bigint, b: bigint) => bigint
  strLength: (v: bigint) => number
  strLetterOf: (idx: bigint, s: bigint) => bigint
  strContains: (hay: bigint, needle: bigint) => number
  valCompare: (a: bigint, b: bigint) => number
  scratchMod: (a: number, b: number) => number
  scratchRound: (x: number) => number
}

function exported<T>(instance: WebAssembly.Instance, name: string): T {
  const fn = instance.exports[name]
  if (typeof fn !== 'function') throw new Error(`missing export: ${name}`)
  return fn as T
}

const api2: Api = await (async (): Promise<Api> => {
  const builder = new WasmModuleBuilder()
  builder.addMemory(1, undefined, 'memory')
  const alloc = builder.addImportFunc('env', 'alloc', [ValType.i32], [ValType.i32])
  const valToNumber = builder.addImportFunc('env', 'valToNumber', [ValType.i64], [ValType.f64])
  const parseStrToNum = builder.addImportFunc('env', 'parseStrToNum', [ValType.i32], [ValType.f64])
  const valToString = builder.addImportFunc('env', 'valToString', [ValType.i64], [ValType.i64])
  const refs = emitRuntimeOps(builder, { alloc, valToNumber, parseStrToNum, valToString }, { asciiTableBase: TABLE_BASE })
  expect(refs.strFlatten).toBe(4)
  expect(refs.strConcat).toBe(5)
  const bytes_ = builder.build()
  expect(WebAssembly.validate(bytes_)).toBe(true)
  const { instance } = await WebAssembly.instantiate(bytes_, {
    env: { alloc: hostAlloc, valToNumber: hostValToNumber, parseStrToNum: hostParseStrToNum, valToString: hostValToString },
  })
  memory = instance.exports.memory as WebAssembly.Memory
  // Copy the static string pool into linear memory, then reset the heap top.
  new Uint8Array(memory.buffer).set(pool.bytes, POOL_BASE)
  heapTop = POOL_BASE + pool.byteLength
  heapTop = (heapTop + 7) & ~7
  // Pre-populate the ASCII single-char table before any tests run.
  for (let c = 0; c < 128; c++) {
    const entry = pool.lookup(String.fromCharCode(c))
    if (!entry) throw new Error('missing pooled ASCII char')
    view().setBigUint64(TABLE_BASE + c * 8, entry.value, true)
  }
  return {
    strFlatten: exported(instance, '$strFlatten'),
    strConcat: exported(instance, '$strConcat'),
    strLength: exported(instance, '$strLength'),
    strLetterOf: exported(instance, '$strLetterOf'),
    strContains: exported(instance, '$strContains'),
    valCompare: exported(instance, '$valCompare'),
    scratchMod: exported(instance, '$scratchMod'),
    scratchRound: exported(instance, '$scratchRound'),
  }
})()

// Re-export under the expected name for the tests below.
const {
  strFlatten: _sf,
  strConcat: _sc,
  strLength: _sl,
  strLetterOf: _slo,
  strContains: _scon,
  valCompare: _vc,
  scratchMod: _sm,
  scratchRound: _sr,
} = api2

const testApi: Api = {
  strFlatten: _sf,
  strConcat: _sc,
  strLength: _sl,
  strLetterOf: _slo,
  strContains: _scon,
  valCompare: _vc,
  scratchMod: _sm,
  scratchRound: _sr,
}

// Scratch-level helpers for expected values.
const scratchStr = (v: number | boolean | string): string =>
  typeof v === 'number' ? String(v) : typeof v === 'boolean' ? String(v) : v
const toVal = (v: number | boolean | string): bigint =>
  typeof v === 'number' ? numV(v) : typeof v === 'boolean' ? boolV(v) : strV(v)

const foldAscii = (s: string): string => s.replace(/[A-Z]/g, (c) => c.toLowerCase())

function expectedLetterOf(idx: unknown, s: string): string {
  const t = Math.trunc(toNumber(idx))
  if (Number.isNaN(t) || t < 1 || t > s.length) return ''
  return s[t - 1] ?? ''
}

const isLatin = (v: bigint): boolean => (strHeader(v).flags & WSTR_FLAG_LATIN1) !== 0

// ---------------------------------------------------------------------------
// Tests.
// ---------------------------------------------------------------------------

describe('strConcat', () => {
  const values: (number | boolean | string)[] = [
    '',
    'a',
    'abc',
    'Hello',
    'héllo',
    '日本',
    '😀',
    'a😀b',
    ' ',
    0,
    -0,
    42,
    3.14,
    -2.5,
    1e21,
    0.1 + 0.2,
    Number.POSITIVE_INFINITY,
    true,
    false,
  ]

  test('concatenation matches JS string join', () => {
    for (const a of values) {
      for (const b of values) {
        const r = testApi.strConcat(toVal(a), toVal(b))
        expect(readValString(r)).toBe(scratchStr(a) + scratchStr(b))
      }
    }
  })

  test('empty fast path returns the other operand unchanged', () => {
    const v = toVal('hello')
    expect(testApi.strConcat(VAL_EMPTY_STR, v)).toBe(v)
    expect(testApi.strConcat(v, VAL_EMPTY_STR)).toBe(v)
    expect(testApi.strConcat(VAL_EMPTY_STR, VAL_EMPTY_STR)).toBe(VAL_EMPTY_STR)
  })

  test('latin-1 + latin-1 stays latin-1, mixed becomes UTF-16', () => {
    const latin = testApi.strConcat(toVal('abc'), toVal('héllo'))
    expect(isLatin(latin)).toBe(true)
    const mixed = testApi.strConcat(toVal('abc'), toVal('日本'))
    expect(isLatin(mixed)).toBe(false)
    expect(readValString(mixed)).toBe('abc日本')
    const mixed2 = testApi.strConcat(toVal('日本'), toVal('abc'))
    expect(isLatin(mixed2)).toBe(false)
    const wide = testApi.strConcat(toVal('日本'), toVal('テスト'))
    expect(isLatin(wide)).toBe(false)
    expect(strHeader(wide).len).toBe(5)
  })

  test('length header tracks code units across surrogate pairs', () => {
    const r = testApi.strConcat(toVal('😀'), toVal('ab'))
    expect(strHeader(r).len).toBe(4)
    expect(readValString(r)).toBe('😀ab')
  })

  test('new WStr initializes numCache to 0.0', () => {
    const r = testApi.strConcat(toVal('ab'), toVal('cd'))
    const { ptr } = strHeader(r)
    expect(view().getFloat64(ptr + 8, true)).toBe(0)
    expect(view().getUint32(ptr + 4, true) & WSTR_FLAG_NUM_CACHED).toBe(0)
  })
})

describe('strLength', () => {
  test('string code-unit lengths incl. astral characters', () => {
    const cases: [string, number][] = [
      ['', 0],
      ['a', 1],
      ['hello', 5],
      ['héllo', 5],
      ['日本', 2],
      ['😀', 2],
      ['a😀b', 4],
      [' ', 1],
    ]
    for (const [s, len] of cases) expect(testApi.strLength(strV(s))).toBe(len)
  })

  test('non-strings go through valToString', () => {
    expect(testApi.strLength(numV(123))).toBe(3)
    expect(testApi.strLength(numV(3.14))).toBe(4)
    expect(testApi.strLength(numV(-0))).toBe(1) // "-0" stringifies to "0"
    expect(testApi.strLength(numV(1e21))).toBe('1e+21'.length)
    expect(testApi.strLength(boolV(true))).toBe(4)
    expect(testApi.strLength(boolV(false))).toBe(5)
    expect(testApi.strLength(numV(Number.NaN))).toBe(3) // "NaN"
  })
})

describe('strLetterOf', () => {
  test('1-based indexing with truncation toward zero', () => {
    const strs = ['hello', 'héllo', '日本', '😀ab', 'a😀b', 'x']
    const idxs: (number | boolean | string)[] = [
      1, 2, 3, 5, 0, -1, 2.9, 1.1, -0.5, '2', ' 3 ', '2.9', true, false, '', 'hello',
      Number.NaN, Number.POSITIVE_INFINITY, Number.NEGATIVE_INFINITY, 100,
    ]
    for (const s of strs) {
      for (const idx of idxs) {
        expect(readValString(testApi.strLetterOf(toVal(idx), strV(s)))).toBe(expectedLetterOf(idx, s))
      }
    }
  })

  test('non-string haystacks and numeric indices', () => {
    expect(readValString(testApi.strLetterOf(numV(2), numV(12345)))).toBe('2')
    expect(readValString(testApi.strLetterOf(numV(1), boolV(true)))).toBe('t')
    expect(readValString(testApi.strLetterOf(toVal('last'), strV('hello')))).toBe('')
  })

  test('ASCII codes below 128 come from the pre-populated table', () => {
    const d = view()
    for (const [s, idx, ch] of [['hello', 1, 104], ['ABC', 2, 66], ['héllo', 2, 233]] as const) {
      const r = testApi.strLetterOf(numV(idx), strV(s))
      if (ch < 128) expect(r).toBe(d.getBigUint64(TABLE_BASE + ch * 8, true))
      else expect(readValString(r)).toBe(String.fromCharCode(ch))
    }
    // UTF-16 source with a non-ASCII unit allocates (still correct value).
    const r = testApi.strLetterOf(numV(1), strV('日本'))
    expect(readValString(r)).toBe('日')
    expect(isLatin(r)).toBe(false)
  })
})

describe('strContains', () => {
  test('case-insensitive substring search across encodings', () => {
    const hays: (number | boolean | string)[] = [
      'Hello World',
      'hello',
      'HELLO',
      '',
      'abcABC',
      'héllo HÉLLO',
      '日本語テスト日本',
      '😀abc😀',
      'aaa',
      'abc',
      12345,
      true,
    ]
    const needles: (number | boolean | string)[] = [
      '',
      'h',
      'H',
      'hello',
      'HELLO',
      'ell',
      'WORLD',
      'o W',
      'é',
      'É',
      '日本',
      '本語',
      'テスト日',
      '😀',
      'aa',
      'aaa',
      'aaaa',
      'xyz',
      'abc',
      'ABC',
      '234',
      'true',
      'TRUE',
    ]
    for (const h of hays) {
      for (const n of needles) {
        const expected = foldAscii(scratchStr(h)).includes(foldAscii(scratchStr(n))) ? 1 : 0
        expect(testApi.strContains(toVal(h), toVal(n))).toBe(expected)
      }
    }
  })

  test('edge cases: empty needle, empty haystack, longer needle', () => {
    expect(testApi.strContains(strV('abc'), strV(''))).toBe(1)
    expect(testApi.strContains(strV(''), strV(''))).toBe(1)
    expect(testApi.strContains(strV(''), strV('a'))).toBe(0)
    expect(testApi.strContains(strV('ab'), strV('abc'))).toBe(0)
    expect(testApi.strContains(strV('abc'), strV('abc'))).toBe(1)
    expect(testApi.strContains(strV('a'), strV('A'))).toBe(1)
  })
})

describe('valCompare', () => {
  const values: (number | boolean | string)[] = [
    0,
    -0,
    1,
    -1,
    2.5,
    0.5,
    Number.POSITIVE_INFINITY,
    Number.NEGATIVE_INFINITY,
    Number.NaN,
    true,
    false,
    '',
    ' ',
    '   ',
    '0',
    '00',
    '2',
    '10',
    '2.5',
    ' 3 ',
    '0x10',
    '1e2',
    'Infinity',
    '-Infinity',
    'hello',
    'Hello',
    'HELLO',
    'apple',
    'Banana',
    'abc',
    'ABC',
    'aBC',
    'z',
    'Z',
    'héllo',
    'HÉLLO',
    '日本',
    '😀',
    'a😀',
    '2a',
    'a2',
    '.5',
    '5.',
  ]

  test('matches Scratch compare semantics normalized to -1/0/1', () => {
    // NOTE: the WASM implementation folds case ASCII-only (`A-Z` -> `a-z`)
    // per its spec, while `compare` uses full `String.prototype.toLowerCase`.
    // Pairs whose strings contain non-ASCII cased characters (e.g. `É`) take
    // the string path with different results; they are skipped here and
    // pinned to the ASCII-fold behavior in the dedicated test below.
    const hasNonAsciiCase = (v: number | boolean | string): boolean => {
      if (typeof v !== 'string') return false
      return v.toLowerCase() !== foldAscii(v)
    }
    for (const a of values) {
      for (const b of values) {
        if (hasNonAsciiCase(a) || hasNonAsciiCase(b)) continue
        const d = compare(a, b)
        const expected = d < 0 ? -1 : d > 0 ? 1 : 0
        const got = testApi.valCompare(toVal(a), toVal(b))
        expect(got).toBe(expected)
        expect([1, 0, -1].includes(got)).toBe(true)
      }
    }
  })

  test('non-ASCII case folds ASCII-only (É vs é compare nonzero)', () => {
    expect(testApi.valCompare(toVal('héllo'), toVal('HÉLLO'))).toBe(1)
    expect(testApi.valCompare(toVal('HÉLLO'), toVal('héllo'))).toBe(-1)
  })

  test('targeted numeric and lexicographic cases', () => {
    expect(testApi.valCompare(toVal('10'), toVal('9'))).toBe(1)
    expect(testApi.valCompare(toVal(2), toVal('10'))).toBe(-1)
    expect(testApi.valCompare(toVal(true), toVal(1))).toBe(0)
    expect(testApi.valCompare(toVal('ABC'), toVal('abc'))).toBe(0)
    expect(testApi.valCompare(toVal('apple'), toVal('Banana'))).toBe(-1)
    expect(testApi.valCompare(toVal(''), toVal(0))).toBe(-1)
    expect(testApi.valCompare(toVal('Infinity'), toVal(Number.POSITIVE_INFINITY))).toBe(0)
    expect(testApi.valCompare(toVal(Number.NEGATIVE_INFINITY), toVal(0))).toBe(-1)
    expect(testApi.valCompare(toVal(-0), toVal(0))).toBe(0)
  })

  test('uses numCache: numeric vs whitespace-zero vs NaN states', () => {
    const numPtr = writeNewWStr('123')
    const numVal = encodeStrPtrValue(numPtr)
    expect(testApi.valCompare(numVal, toVal(123))).toBe(0)
    const hdr = readWStrHeader(memory, numPtr)
    expect(hdr.flags & WSTR_FLAG_NUM_CACHED).not.toBe(0)
    expect((hdr.flags & WSTR_NUM_STATE_MASK) >> WSTR_NUM_STATE_SHIFT).toBe(WSTR_NUM_NUMBER)

    // Whitespace-only goes lexical (state 3), matching Scratch compare.
    const wsPtr = writeNewWStr('   ')
    const wsVal = encodeStrPtrValue(wsPtr)
    expect(testApi.valCompare(wsVal, toVal(0))).not.toBe(0)
    const wsHdr = readWStrHeader(memory, wsPtr)
    expect((wsHdr.flags & WSTR_NUM_STATE_MASK) >> WSTR_NUM_STATE_SHIFT).not.toBe(WSTR_NUM_NUMBER)

    // Invalid numeric goes lexical (state NaN).
    const nanPtr = writeNewWStr('abc')
    const nanVal = encodeStrPtrValue(nanPtr)
    expect(testApi.valCompare(nanVal, toVal(0))).not.toBe(0)
    void WSTR_NUM_NUMBER
  })
})

describe('scratchMod', () => {
  test('floored modulo incl. negatives and fractions', () => {
    const cases: [number, number][] = [
      [7, 3],
      [-7, 3],
      [7, -3],
      [-7, -3],
      [6, 3],
      [5.5, 2],
      [-5.5, 2],
      [5.5, -2],
      [0, 5],
      [1, 3],
      [10, 10],
      [2.75, 0.5],
    ]
    for (const [a, b] of cases) expect(testApi.scratchMod(a, b)).toBe(scratchMod(a, b))
  })

  test('zero divisor and NaN operands yield NaN', () => {
    for (const [a, b] of [[5, 0], [0, 0], [-3, 0], [5, -0], [Number.NaN, 3], [3, Number.NaN], [Number.NaN, Number.NaN]] as const) {
      expect(testApi.scratchMod(a, b)).toBeNaN()
      expect(scratchMod(a, b)).toBeNaN()
    }
  })
})

describe('scratchRound', () => {
  test('JS Math.round semantics incl. halves and -0', () => {
    const cases = [
      0, -0, 0.5, -0.5, 0.49, 0.51, 1.5, 2.5, -1.5, -2.5, -0.6, 3.7, -3.7,
      123.456, 0.49999999999999994, 4503599627370496, -4503599627370496,
      1e21, -1e21, 100, -100,
    ]
    for (const x of cases) {
      const got = testApi.scratchRound(x)
      const want = Math.round(x)
      if (Object.is(want, -0)) expect(Object.is(got, -0)).toBe(true)
      else expect(got).toBe(want)
    }
  })

  test('NaN and infinities pass through', () => {
    expect(testApi.scratchRound(Number.NaN)).toBeNaN()
    expect(testApi.scratchRound(Number.POSITIVE_INFINITY)).toBe(Number.POSITIVE_INFINITY)
    expect(testApi.scratchRound(Number.NEGATIVE_INFINITY)).toBe(Number.NEGATIVE_INFINITY)
  })
})

describe('Cons rope (xyo-cpp WSTR_FLAG_CONS)', () => {
  test('10000x left-leaning join stays O(1) concat and flattens without stack overflow', () => {
    let s = strV('0123456789abcdef') // len 16 seed so every join takes the Cons path
    const one = strV('a')
    const N = 10000
    for (let i = 0; i < N; i++) {
      s = testApi.strConcat(s, one)
    }
    const wantLen = 16 + N
    // O(1) length without flattening.
    expect(testApi.strLength(s)).toBe(wantLen)
    const ptr = decodeStrPtr(s)
    // Root must be a Cons node (32 bytes).
    const hdr = readWStrHeader(memory, ptr)
    expect(hdr.flags & WSTR_FLAG_CONS).not.toBe(0)
    expect(hdr.len).toBe(wantLen)
    // Host decoding reads through Cons iteratively.
    const text = readWStr(memory, ptr)
    expect(text.length).toBe(wantLen)
    expect(text.slice(0, 16)).toBe('0123456789abcdef')
    expect(text.slice(16)).toBe('a'.repeat(N))
    // Explicit flatten materializes flatPtr and preserves content.
    const flat = testApi.strFlatten(ptr)
    expect(flat).not.toBe(ptr)
    expect(view().getUint32(ptr + 24, true)).toBe(flat)
    expect(readWStr(memory, flat)).toBe(text)
    expect(readWStr(memory, ptr)).toBe(text)
    // Flatten is idempotent.
    expect(testApi.strFlatten(ptr)).toBe(flat)
    // Flat operand fast path still works for small strings.
    const small = testApi.strConcat(strV('ab'), strV('cd'))
    expect(readValString(small)).toBe('abcd')
  })

  test('rope strLetterOf / strContains / valCompare match flat semantics', () => {
    let rope = strV('0123456789abcdef')
    const one = strV('a')
    for (let i = 0; i < 200; i++) rope = testApi.strConcat(rope, one)
    const flatText = readWStr(memory, decodeStrPtr(rope))
    const flat = strV(flatText)
    // letterOf: first, boundary, middle, last, out-of-range
    for (const idx of [1, 16, 17, 100, flatText.length, flatText.length + 1, 0, -1]) {
      expect(readValString(testApi.strLetterOf(numV(idx), rope))).toBe(
        readValString(testApi.strLetterOf(numV(idx), flat)),
      )
    }
    expect(readValString(testApi.strLetterOf(numV(1), rope))).toBe('0')
    expect(readValString(testApi.strLetterOf(numV(17), rope))).toBe('a')
    // contains (case-insensitive)
    expect(testApi.strContains(rope, strV('abcdefa'))).toBe(1)
    expect(testApi.strContains(rope, strV('ABCDEFA'))).toBe(1)
    expect(testApi.strContains(rope, strV('zzz'))).toBe(0)
    expect(testApi.strContains(rope, strV(''))).toBe(1)
    // compare: rope vs identical flat -> 0; vs smaller/larger -> -1/1
    expect(testApi.valCompare(rope, flat)).toBe(0)
    expect(testApi.valCompare(flat, rope)).toBe(0)
    expect(testApi.valCompare(rope, strV(flatText + 'b'))).toBe(-1)
    expect(testApi.valCompare(strV(flatText + 'b'), rope)).toBe(1)
  })

  test('mixed-encoding rope widens to UTF-16 on flatten', () => {
    let rope = strV('0123456789abcdef')
    const uni = strV('日本')
    for (let i = 0; i < 50; i++) rope = testApi.strConcat(rope, uni)
    const text = readWStr(memory, decodeStrPtr(rope))
    expect(text.length).toBe(16 + 50 * 2)
    expect(text.slice(16, 18)).toBe('日本')
    // Latin-1 bit must be clear when any leaf is wide.
    expect(isLatin(rope)).toBe(false)
    expect(testApi.strLength(rope)).toBe(text.length)
    expect(readValString(testApi.strLetterOf(numV(17), rope))).toBe('日')
    expect(testApi.strContains(rope, strV('本日'))).toBe(1)
    expect(testApi.strContains(rope, strV('あいう'))).toBe(0)
    expect(testApi.strContains(rope, strV('日本'))).toBe(1)
    const flat = testApi.strFlatten(decodeStrPtr(rope))
    expect(readWStr(memory, flat)).toBe(text)
  })
})
