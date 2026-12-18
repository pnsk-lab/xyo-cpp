import { describe, expect, test } from 'bun:test'
import { ValType, WasmModuleBuilder } from './encoder'
import { emitRuntimeCore, boxString } from './runtime-core'
import {
  TAG_BASE,
  TAG_COLOR,
  TAG_STR,
  VAL_EMPTY_STR,
  VAL_FALSE,
  VAL_NAN,
  VAL_TRUE,
  VAL_UNDEFINED,
  SMALL_INT_MAX,
  SMALL_INT_MIN,
  WSTR_FLAG_LATIN1,
  WSTR_FLAG_NUM_CACHED,
  WSTR_HEADER_BYTES as WSTR_HEADER_SIZE,
  WSTR_NUM_NAN,
  WSTR_NUM_NUMBER,
  WSTR_NUM_STATE_MASK,
  WSTR_NUM_STATE_SHIFT,
  WSTR_NUM_UNCACHED,
  WSTR_NUM_WHITESPACE_ZERO,
  WasmStaticStringPool,
  encodeStrPtrValue,
} from './value-abi'

type RtExports = {
  memory: WebAssembly.Memory
  $alloc: (n: number) => number
  $numCanonical: (x: number) => bigint
  $parseStrToNum: (ptr: number) => number
  $valToNumber: (v: bigint) => number
  $valToBool: (v: bigint) => number
  $intToStr: (n: number) => bigint
  $valToString: (v: bigint) => bigint
  $heapPtr: WebAssembly.Global
  $curTargetVarBase: WebAssembly.Global
}

async function setup(heapStart = 1024) {
  const b = new WasmModuleBuilder()
  emitRuntimeCore(b, { initialHeapPtr: heapStart })
  const bytes = b.build()
  expect(WebAssembly.validate(bytes)).toBe(true)
  const { instance } = await WebAssembly.instantiate(bytes)
  const e = instance.exports as unknown as RtExports
  // sanity
  for (const k of ['$alloc', '$numCanonical', '$parseStrToNum', '$valToNumber', '$valToBool', '$intToStr', '$valToString', 'memory', '$heapPtr', '$curTargetVarBase']) {
    expect((e as Record<string, unknown>)[k]).toBeDefined()
  }
  return { instance, e }
}

async function setupValToString(opts: { withFormat?: boolean } = {}) {
  const heapBase = 1024
  const pool = new WasmStaticStringPool(heapBase)
  const sentinel = pool.intern('FORMAT_SENTINEL')
  const heapStart = pool.base + pool.byteLength
  const b = new WasmModuleBuilder()
  let formatIdx: number | undefined
  const formatCalls: number[] = []
  if (opts.withFormat) {
    formatIdx = b.addImportFunc('host', 'formatF64', [ValType.f64], [ValType.i64])
  }
  const ptrOf = (s: string): number => pool.lookup(s)!.ptr
  emitRuntimeCore(b, {
    initialHeapPtr: heapStart,
    staticStrings: {
      truePtr: ptrOf('true'),
      falsePtr: ptrOf('false'),
      nanPtr: ptrOf('NaN'),
      infPtr: ptrOf('Infinity'),
      negInfPtr: ptrOf('-Infinity'),
    },
    formatF64FuncIdx: formatIdx,
  })
  b.addDataSegment(pool.base, pool.bytes)
  const bytes = b.build()
  expect(WebAssembly.validate(bytes)).toBe(true)
  const sentinelValue = encodeStrPtrValue(sentinel.ptr)
  const imports = opts.withFormat
    ? {
        host: {
          formatF64: (x: number): bigint => {
            formatCalls.push(x)
            return sentinelValue
          },
        },
      }
    : {}
  const { instance } = await WebAssembly.instantiate(bytes, imports)
  const e = instance.exports as unknown as RtExports
  return { instance, e, pool, formatCalls, sentinelValue, ptrOf }
}

function memU8(e: RtExports): Uint8Array {
  return new Uint8Array(e.memory.buffer)
}
function memDV(e: RtExports): DataView {
  return new DataView(e.memory.buffer)
}
function f64Bits(x: number): bigint {
  const b = new ArrayBuffer(8)
  new DataView(b).setFloat64(0, x, true)
  return new DataView(b).getBigInt64(0, true)
}
function numVal(x: number): bigint {
  if (Number.isNaN(x)) return VAL_NAN
  return f64Bits(x)
}
function makeLatin1Str(e: RtExports, s: string): { ptr: number; boxed: bigint } {
  const bytes = [...s].map((ch) => ch.charCodeAt(0) & 0xff)
  const ptr = e.$alloc(16 + bytes.length)
  const dv = memDV(e)
  const u8 = memU8(e)
  dv.setUint32(ptr, bytes.length, true)
  dv.setUint32(ptr + 4, 1, true) // Latin1, uncached
  dv.setFloat64(ptr + 8, 0, true)
  for (let i = 0; i < bytes.length; i++) u8[ptr + 16 + i] = bytes[i]!
  return { ptr, boxed: boxString(ptr) }
}
function readStr(e: RtExports, ptr: number): { len: number; flags: number; cache: number; text: string } {
  const dv = memDV(e)
  const u8 = memU8(e)
  const len = dv.getUint32(ptr, true)
  const flags = dv.getUint32(ptr + 4, true)
  const cache = dv.getFloat64(ptr + 8, true)
  let text = ''
  const latin = (flags & 1) !== 0
  if (latin) {
    for (let i = 0; i < len; i++) text += String.fromCharCode(u8[ptr + 16 + i]!)
  } else {
    for (let i = 0; i < len; i++) text += String.fromCharCode(dv.getUint16(ptr + 16 + i * 2, true))
  }
  return { len, flags, cache, text }
}
function strOf(e: RtExports, v: bigint): string {
  if (v === VAL_EMPTY_STR) return ''
  const ptr = Number(v & 0xffffffffn)
  return readStr(e, ptr).text
}

describe('unified value-abi tags', () => {
  test('tag constants match value-abi', async () => {
    expect(TAG_BASE).toBe(0x7ff8_0000_0000_0000n)
    expect(TAG_STR).toBe(0x7ff9_0000_0000_0000n)
    expect(TAG_COLOR).toBe(0x7ffa_0000_0000_0000n)
    expect(VAL_NAN).toBe(0x7ff8_0000_0000_0000n)
    expect(VAL_FALSE).toBe(0x7ff8_0000_0000_0001n)
    expect(VAL_TRUE).toBe(0x7ff8_0000_0000_0002n)
    expect(VAL_EMPTY_STR).toBe(0x7ff8_0000_0000_0003n)
    expect(VAL_UNDEFINED).toBe(0x7ff8_0000_0000_0004n)
    expect(WSTR_HEADER_SIZE).toBe(16)
    expect(WSTR_FLAG_LATIN1).toBe(0x1)
    expect(WSTR_FLAG_NUM_CACHED).toBe(0x2)
    expect(WSTR_NUM_STATE_SHIFT).toBe(2)
    expect(WSTR_NUM_STATE_MASK).toBe(0xc)
    expect(WSTR_NUM_UNCACHED).toBe(0)
    expect(WSTR_NUM_NUMBER).toBe(1)
    expect(WSTR_NUM_NAN).toBe(2)
    expect(WSTR_NUM_WHITESPACE_ZERO).toBe(3)
  })
  test('boxString uses TAG_STR', async () => {
    expect(boxString(0x1234)).toBe(TAG_STR | 0x1234n)
    expect(encodeStrPtrValue(0x1234)).toBe(boxString(0x1234))
  })
  test('emitMemory:false lets caller add memory', async () => {
    const b = new WasmModuleBuilder()
    b.addMemory(1, undefined, 'memory')
    emitRuntimeCore(b, { emitMemory: false, initialHeapPtr: 2048 })
    const bytes = b.build()
    expect(WebAssembly.validate(bytes)).toBe(true)
    const { instance } = await WebAssembly.instantiate(bytes)
    const e = instance.exports as unknown as RtExports
    expect((e.$heapPtr.value as number)).toBe(2048)
    const p = e.$alloc(8)
    expect(p % 8).toBe(0)
  })
})

describe('runtime-core alloc + globals', () => {
  test('heap globals exist and heapPtr starts', async () => {
    const { e } = await setup(1024)
    expect((e.$heapPtr.value as number)).toBe(1024)
    expect((e.$curTargetVarBase.value as number)).toBe(0)
  })
  test('alloc aligns to 8 and bumps heapPtr', async () => {
    const { e } = await setup(1024)
    const p0 = e.$alloc(1)
    expect(p0 % 8).toBe(0)
    const p1 = e.$alloc(1)
    expect(p1 - p0).toBe(8)
    const p2 = e.$alloc(8)
    expect(p2 - p1).toBe(8)
    const p3 = e.$alloc(9)
    expect(p3 - p2).toBe(8)
    expect(p3 % 8).toBe(0)
    expect((e.$heapPtr.value as number)).toBe(p3 + 16)
  })
  test('alloc grows memory for large requests', async () => {
    const { e } = await setup(1024)
    const before = e.memory.buffer.byteLength
    const p = e.$alloc(70000)
    expect(e.memory.buffer.byteLength).toBeGreaterThan(before)
    // pointer usable
    const u8 = memU8(e)
    u8[p] = 0xab
    u8[p + 69999] = 0xcd
    expect(u8[p]).toBe(0xab)
    expect(u8[p + 69999]).toBe(0xcd)
    expect(p % 8).toBe(0)
  })
})

describe('numCanonical', () => {
  test('preserves numbers, canonicalizes NaN', async () => {
    const { e } = await setup()
    expect(e.$numCanonical(3.14)).toBe(f64Bits(3.14))
    expect(e.$numCanonical(0)).toBe(f64Bits(0))
    expect(e.$numCanonical(-0)).toBe(f64Bits(-0))
    expect(e.$numCanonical(Infinity)).toBe(f64Bits(Infinity))
    expect(e.$numCanonical(-Infinity)).toBe(f64Bits(-Infinity))
    expect(e.$numCanonical(-123.456)).toBe(f64Bits(-123.456))
    expect(e.$numCanonical(NaN)).toBe(VAL_NAN)
    // non-canonical NaN payload also canonicalizes
    const dv = new DataView(new ArrayBuffer(8))
    dv.setBigUint64(0, 0x7ff8000000000001n, true)
    const weird = dv.getFloat64(0, true)
    expect(Number.isNaN(weird)).toBe(true)
    expect(e.$numCanonical(weird)).toBe(VAL_NAN)
  })
})

describe('parseStrToNum + valToNumber', () => {
  test('valToNumber numbers and singletons', async () => {
    const { e } = await setup()
    expect(e.$valToNumber(numVal(42.5))).toBe(42.5)
    expect(e.$valToNumber(numVal(-0))).toBe(-0)
    expect(Object.is(e.$valToNumber(numVal(-0)), -0)).toBe(true)
    expect(e.$valToNumber(numVal(Infinity))).toBe(Infinity)
    expect(e.$valToNumber(numVal(-Infinity))).toBe(-Infinity)
    expect(e.$valToNumber(VAL_NAN)).toBe(0)
    expect(e.$valToNumber(f64Bits(NaN))).toBe(0)
    expect(e.$valToNumber(VAL_TRUE)).toBe(1)
    expect(e.$valToNumber(VAL_FALSE)).toBe(0)
    expect(e.$valToNumber(VAL_EMPTY_STR)).toBe(0)
    expect(e.$valToNumber(VAL_UNDEFINED)).toBe(0)
  })
  test('parses decimal / whitespace / sign', async () => {
    const { e } = await setup()
    const cases: [string, number][] = [
      ['0', 0], ['123', 123], ['-456', -456], ['+7', 7],
      ['  12.5  ', 12.5], ['.5', 0.5], ['5.', 5], ['-.5', -0.5],
      ['1e3', 1000], ['1E-2', 0.01], ['-2.5e2', -250], ['5.e3', 5000],
      ['0.1', 0.1], ['  -0  ', -0],
    ]
    for (const [s, want] of cases) {
      const { boxed } = makeLatin1Str(e, s)
      const got = e.$valToNumber(boxed)
      if (Object.is(want, -0)) expect(Object.is(got, -0)).toBe(true)
      else expect(got).toBe(want)
    }
  })
  test('parses hex bin oct Infinity, empty/ws, NaN', async () => {
    const { e } = await setup()
    expect(e.$valToNumber(makeLatin1Str(e, '0x10').boxed)).toBe(16)
    expect(e.$valToNumber(makeLatin1Str(e, '0Xff').boxed)).toBe(255)
    expect(e.$valToNumber(makeLatin1Str(e, '-0x10').boxed)).toBe(-16)
    expect(e.$valToNumber(makeLatin1Str(e, '0b101').boxed)).toBe(5)
    expect(e.$valToNumber(makeLatin1Str(e, '-0B11').boxed)).toBe(-3)
    expect(e.$valToNumber(makeLatin1Str(e, '0o17').boxed)).toBe(15)
    expect(e.$valToNumber(makeLatin1Str(e, '0O77').boxed)).toBe(63)
    expect(e.$valToNumber(makeLatin1Str(e, 'Infinity').boxed)).toBe(Infinity)
    expect(e.$valToNumber(makeLatin1Str(e, '-Infinity').boxed)).toBe(-Infinity)
    expect(e.$valToNumber(makeLatin1Str(e, '+Infinity').boxed)).toBe(Infinity)
    // empty / whitespace -> 0
    expect(e.$valToNumber(makeLatin1Str(e, '').boxed)).toBe(0)
    expect(e.$valToNumber(makeLatin1Str(e, '   ').boxed)).toBe(0)
    expect(e.$valToNumber(makeLatin1Str(e, '\t\n ').boxed)).toBe(0)
    // invalid -> 0 (NaN canonical)
    for (const s of ['abc', '12a', '0x', '0b2', '0o8', '1e', '--1', 'Infinityx', '0x1g', '']) {
      if (s === '') continue
      expect(e.$valToNumber(makeLatin1Str(e, s).boxed)).toBe(0)
    }
  })
  test('parseStrToNum returns values and sets numState', async () => {
    const { e } = await setup()
    const check = (s: string, want: number, state: number) => {
      const { ptr } = makeLatin1Str(e, s)
      const got = e.$parseStrToNum(ptr)
      if (Number.isNaN(want)) expect(Number.isNaN(got)).toBe(true)
      else if (Object.is(want, -0)) expect(Object.is(got, -0)).toBe(true)
      else expect(got).toBe(want)
      const st = readStr(e, ptr)
      expect(st.flags & 2).toBe(2)
      expect((st.flags >> 2) & 3).toBe(state)
      if (state === 2) expect(Number.isNaN(st.cache)).toBe(true)
      else if (Object.is(want, -0)) expect(Object.is(st.cache, -0)).toBe(true)
      else expect(st.cache).toBe(want)
    }
    check('123', 123, 1)
    check('   ', 0, 3)
    check('', 0, 3)
    check('abc', NaN, 2)
    check('Infinity', Infinity, 1)
    check('0x10', 16, 1)
  })
  test('valToNumber caches: mutating data keeps cached value', async () => {
    const { e } = await setup()
    const { ptr, boxed } = makeLatin1Str(e, '123')
    expect(e.$valToNumber(boxed)).toBe(123)
    let st = readStr(e, ptr)
    expect(st.flags & 2).toBe(2)
    // mutate underlying chars to "999"
    const u8 = memU8(e)
    u8[ptr + 16] = 57; u8[ptr + 17] = 57; u8[ptr + 18] = 57
    expect(e.$valToNumber(boxed)).toBe(123)
    // NaN caching: invalid sticks as NaN->0 even after fix
    const bad = makeLatin1Str(e, 'abc')
    expect(e.$valToNumber(bad.boxed)).toBe(0)
    const u8b = memU8(e)
    u8b[bad.ptr + 16] = 49; u8b[bad.ptr + 17] = 50; u8b[bad.ptr + 18] = 51
    expect(e.$valToNumber(bad.boxed)).toBe(0)
    st = readStr(e, bad.ptr)
    expect(Number.isNaN(st.cache)).toBe(true)
  })
})

describe('valToBool', () => {
  test('singletons and numbers', async () => {
    const { e } = await setup()
    expect(e.$valToBool(VAL_TRUE)).toBe(1)
    expect(e.$valToBool(VAL_FALSE)).toBe(0)
    expect(e.$valToBool(VAL_EMPTY_STR)).toBe(0)
    expect(e.$valToBool(VAL_UNDEFINED)).toBe(0)
    expect(e.$valToBool(VAL_NAN)).toBe(0)
    expect(e.$valToBool(numVal(0))).toBe(0)
    expect(e.$valToBool(numVal(-0))).toBe(0)
    expect(e.$valToBool(numVal(1))).toBe(1)
    expect(e.$valToBool(numVal(-3.2))).toBe(1)
    expect(e.$valToBool(numVal(Infinity))).toBe(1)
    expect(e.$valToBool(f64Bits(NaN))).toBe(0)
  })
  test('strings: empty, "0", "false" variants falsy; others truthy', async () => {
    const { e } = await setup()
    const falsy = ['', '0', 'false', 'FALSE', 'False', 'fAlSe']
    for (const s of falsy) {
      expect(e.$valToBool(makeLatin1Str(e, s).boxed)).toBe(0)
    }
    const truthy = ['1', '0.0', ' 0 ', 'false ', ' false', 'true', 'hello', '00', 'Falsey', '  ']
    for (const s of truthy) {
      // '  ' len=2 whitespace-only is truthy per spec (only len==0 is falsy)
      expect(e.$valToBool(makeLatin1Str(e, s).boxed)).toBe(1)
    }
  })
})

describe('intToStr', () => {
  test('formats integers incl. edges', async () => {
    const { e } = await setup()
    const cases: [number, string][] = [
      [0, '0'], [123, '123'], [-456, '-456'], [1, '1'], [-1, '-1'],
      [10, '-10'.slice(1)], [-10, '-10'], [1000000, '1000000'],
      [2147483647, '2147483647'], [-2147483648, '-2147483648'],
    ]
    for (const [n, want] of cases) {
      const v = e.$intToStr(n)
      // boxed string tag check: top16 == 0x7ff9
      expect(v >> 48n).toBe(0x7ff9n)
      const ptr = Number(v & 0xffffffffn)
      const st = readStr(e, ptr)
      expect(st.text).toBe(want)
      expect(st.len).toBe(want.length)
      expect(st.flags & 1).toBe(1)
      // round-trips through valToNumber
      expect(e.$valToNumber(v)).toBe(n)
    }
    // "0" is falsy, others truthy
    expect(e.$valToBool(e.$intToStr(0))).toBe(0)
    expect(e.$valToBool(e.$intToStr(42))).toBe(1)
    expect(e.$valToBool(e.$intToStr(-7))).toBe(1)
  })
  test('small-int table returns static pointers with zero heap bump', async () => {
    const heapBase = 1024
    const pool = new WasmStaticStringPool(heapBase)
    const tableBase = pool.internSmallInts()
    expect(pool.smallIntTableBase).toBe(tableBase)
    expect(tableBase % 4).toBe(0)
    const heapStart = pool.base + pool.byteLength
    const b = new WasmModuleBuilder()
    emitRuntimeCore(b, { initialHeapPtr: heapStart, smallIntTableBase: tableBase })
    b.addDataSegment(pool.base, pool.bytes)
    const bytes = b.build()
    expect(WebAssembly.validate(bytes)).toBe(true)
    const { instance } = await WebAssembly.instantiate(bytes)
    const e = instance.exports as unknown as RtExports
    for (const n of [SMALL_INT_MIN, 0, 42, SMALL_INT_MAX]) {
      const heapBefore = (e.$heapPtr.value as number)
      const v = e.$intToStr(n)
      const heapAfter = (e.$heapPtr.value as number)
      expect(heapAfter).toBe(heapBefore)
      expect(v >> 48n).toBe(0x7ff9n)
      const ptr = Number(v & 0xffffffffn)
      expect(ptr).toBe(pool.smallIntPtr(n)!)
      const st = readStr(e, ptr)
      expect(st.text).toBe(String(n))
      expect(st.flags & WSTR_FLAG_LATIN1).toBe(WSTR_FLAG_LATIN1)
      expect(st.flags & WSTR_FLAG_NUM_CACHED).toBe(WSTR_FLAG_NUM_CACHED)
      expect((st.flags & WSTR_NUM_STATE_MASK) >> WSTR_NUM_STATE_SHIFT).toBe(WSTR_NUM_NUMBER)
      expect(st.cache).toBe(n)
      expect(e.$valToNumber(v)).toBe(n)
    }
    for (const n of [SMALL_INT_MIN - 1, SMALL_INT_MAX + 1]) {
      const heapBefore = (e.$heapPtr.value as number)
      const v = e.$intToStr(n)
      const heapAfter = (e.$heapPtr.value as number)
      expect(heapAfter).toBeGreaterThan(heapBefore)
      expect(v >> 48n).toBe(0x7ff9n)
      const ptr = Number(v & 0xffffffffn)
      expect(ptr).toBeGreaterThanOrEqual(heapBefore)
      expect(readStr(e, ptr).text).toBe(String(n))
      expect(e.$valToNumber(v)).toBe(n)
    }
  })
})

describe('valToString', () => {
  test('strings pass through, empty stays empty', async () => {
    const { e } = await setupValToString()
    expect(e.$valToString(VAL_EMPTY_STR)).toBe(VAL_EMPTY_STR)
    const hello = makeLatin1Str(e, 'hello')
    expect(e.$valToString(hello.boxed)).toBe(hello.boxed)
    expect(strOf(e, e.$valToString(hello.boxed))).toBe('hello')
    const emptyAlloc = makeLatin1Str(e, '')
    // allocated empty string passes through as its own box (still decodes to "")
    expect(strOf(e, e.$valToString(emptyAlloc.boxed))).toBe('')
  })
  test('singletons map to static strings, undefined -> empty', async () => {
    const { e, ptrOf } = await setupValToString()
    expect(e.$valToString(VAL_TRUE)).toBe(TAG_STR | BigInt(ptrOf('true')))
    expect(strOf(e, e.$valToString(VAL_TRUE))).toBe('true')
    expect(e.$valToString(VAL_FALSE)).toBe(TAG_STR | BigInt(ptrOf('false')))
    expect(strOf(e, e.$valToString(VAL_FALSE))).toBe('false')
    expect(e.$valToString(VAL_NAN)).toBe(TAG_STR | BigInt(ptrOf('NaN')))
    expect(strOf(e, e.$valToString(VAL_NAN))).toBe('NaN')
    expect(e.$valToString(VAL_UNDEFINED)).toBe(VAL_EMPTY_STR)
  })
  test('numbers: zero, integers, infinities', async () => {
    const { e, ptrOf } = await setupValToString()
    expect(strOf(e, e.$valToString(numVal(0)))).toBe('0')
    expect(strOf(e, e.$valToString(numVal(-0)))).toBe('0')
    expect(strOf(e, e.$valToString(numVal(123)))).toBe('123')
    expect(strOf(e, e.$valToString(numVal(-456)))).toBe('-456')
    expect(strOf(e, e.$valToString(numVal(2147483647)))).toBe('2147483647')
    expect(strOf(e, e.$valToString(numVal(-2147483648)))).toBe('-2147483648')
    expect(e.$valToString(numVal(Infinity))).toBe(TAG_STR | BigInt(ptrOf('Infinity')))
    expect(strOf(e, e.$valToString(numVal(Infinity)))).toBe('Infinity')
    expect(e.$valToString(numVal(-Infinity))).toBe(TAG_STR | BigInt(ptrOf('-Infinity')))
    expect(strOf(e, e.$valToString(numVal(-Infinity)))).toBe('-Infinity')
    // canonical NaN number -> "NaN"
    expect(strOf(e, e.$valToString(numVal(NaN)))).toBe('NaN')
    // non-canonical NaN payload also -> "NaN" (avoid 0..4 which are singletons)
    expect(strOf(e, e.$valToString(0x7ff8000000000005n))).toBe('NaN')
  })
  test('non-integers fall back to trunc without format func', async () => {
    const { e } = await setupValToString()
    // short decimals (<=4 places, bit-exact) format directly in WASM now
    expect(strOf(e, e.$valToString(numVal(3.7)))).toBe('3.7')
    expect(strOf(e, e.$valToString(numVal(-2.5)))).toBe('-2.5')
    // 5+ decimal places still fall back to trunc without host
    expect(strOf(e, e.$valToString(numVal(0.12345)))).toBe('0')
  })
  test('non-integers delegate to formatF64FuncIdx when provided', async () => {
    const { e, formatCalls, sentinelValue } = await setupValToString({ withFormat: true })
    // integer should NOT call host
    const intStr = e.$valToString(numVal(42))
    expect(strOf(e, intStr)).toBe('42')
    expect(formatCalls.length).toBe(0)
    // short decimals are handled in WASM without host
    expect(strOf(e, e.$valToString(numVal(3.14)))).toBe('3.14')
    expect(formatCalls.length).toBe(0)
    // longer decimals still delegate to host
    const out = e.$valToString(numVal(0.12345))
    expect(out).toBe(sentinelValue)
    expect(formatCalls.length).toBe(1)
    expect(formatCalls[0]).toBe(0.12345)
  })
  test('short-decimal fast path matches String(x) bit-exactly', async () => {
    const { e, formatCalls } = await setupValToString({ withFormat: true })
    const cases = [0.5, -0.5, 0.25, 0.75, 12.34, -0.0001, 99999.9999, 0.1]
    for (const x of cases) {
      const v = e.$valToString(numVal(x))
      expect(strOf(e, v)).toBe(String(x))
      const ptr = Number(v & 0xffffffffn)
      const st = readStr(e, ptr)
      expect(st.flags & WSTR_FLAG_LATIN1).toBe(WSTR_FLAG_LATIN1)
      expect(st.flags & WSTR_FLAG_NUM_CACHED).toBe(WSTR_FLAG_NUM_CACHED)
      expect((st.flags & WSTR_NUM_STATE_MASK) >> WSTR_NUM_STATE_SHIFT).toBe(WSTR_NUM_NUMBER)
      expect(st.cache).toBe(x)
    }
    // all handled in WASM: host never called
    expect(formatCalls.length).toBe(0)
    // 5-decimal value falls through to host
    const { e: e2, formatCalls: fc2, sentinelValue: sv2 } = await setupValToString({ withFormat: true })
    expect(strOf(e2, e2.$valToString(numVal(0.5)))).toBe('0.5')
    expect(fc2.length).toBe(0)
    const out = e2.$valToString(numVal(0.12345))
    expect(out).toBe(sv2)
    expect(fc2.length).toBe(1)
    // no-format fallback truncates long decimals
    const { e: e3 } = await setupValToString()
    for (const x of cases) {
      expect(strOf(e3, e3.$valToString(numVal(x)))).toBe(String(x))
    }
    expect(strOf(e3, e3.$valToString(numVal(0.12345)))).toBe('0')
  })
})
