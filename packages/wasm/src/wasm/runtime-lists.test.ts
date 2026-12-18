import { describe, expect, test } from 'bun:test'
import { WasmModuleBuilder } from './encoder'
import { emitRuntimeCore } from './runtime-core'
import { emitRuntimeLists } from './runtime-lists'
import { emitRuntimeOps } from './runtime-ops'
import {
  VAL_EMPTY_STR,
  VAL_NAN,
  encodeStrPtrValue,
  writeWStr,
  wstrByteSizeFor,
} from './value-abi'

type ListExports = {
  memory: WebAssembly.Memory
  $alloc: (n: number) => number
  $listClear: (hdr: number) => void
  $listLength: (hdr: number) => number
  $listAdd: (hdr: number, val: bigint) => void
  $listItemNum: (hdr: number, idx: number) => bigint
  $listReplaceNum: (hdr: number, idx: number, val: bigint) => void
  $listDeleteNum: (hdr: number, idx: number) => void
  $listInsertNum: (hdr: number, idx: number, val: bigint) => void
  $listIndexOf: (hdr: number, needle: bigint) => number
  $listContains: (hdr: number, needle: bigint) => number
}

async function setup(heapStart = 1024) {
  const b = new WasmModuleBuilder()
  const core = emitRuntimeCore(b, { initialHeapPtr: heapStart })
  const ops = emitRuntimeOps(b, {
    alloc: core.alloc,
    valToNumber: core.valToNumber,
    parseStrToNum: core.parseStrToNum,
    valToString: core.valToString,
  })
  emitRuntimeLists(b, { alloc: core.alloc, valToNumber: core.valToNumber, valCompare: ops.valCompare })
  const bytes = b.build()
  expect(WebAssembly.validate(bytes)).toBe(true)
  const { instance } = await WebAssembly.instantiate(bytes)
  const e = instance.exports as unknown as ListExports
  for (const k of ['$alloc', '$listClear', '$listLength', '$listAdd', '$listItemNum', '$listReplaceNum', '$listDeleteNum', '$listInsertNum', '$listIndexOf', '$listContains', 'memory']) {
    expect((e as Record<string, unknown>)[k]).toBeDefined()
  }
  return { e }
}

function f64Bits(x: number): bigint {
  if (Number.isNaN(x)) return VAL_NAN
  const buf = new ArrayBuffer(8)
  new DataView(buf).setFloat64(0, x, true)
  return new DataView(buf).getBigInt64(0, true)
}

function numVal(x: number): bigint {
  return f64Bits(x)
}

function newList(e: ListExports): number {
  const hdr = e.$alloc(16)
  const dv = new DataView(e.memory.buffer)
  dv.setUint32(hdr, 0, true)
  dv.setUint32(hdr + 4, 0, true)
  dv.setUint32(hdr + 8, 0, true)
  dv.setUint32(hdr + 12, 0, true)
  return hdr
}

function header(e: ListExports, hdr: number) {
  const dv = new DataView(e.memory.buffer)
  return {
    dataPtr: dv.getUint32(hdr, true),
    len: dv.getUint32(hdr + 4, true),
    cap: dv.getUint32(hdr + 8, true),
    reserved: dv.getUint32(hdr + 12, true),
  }
}

function itemsOf(e: ListExports, hdr: number): bigint[] {
  const h = header(e, hdr)
  const out: bigint[] = []
  for (let k = 0; k < h.len; k++) out.push(e.$listItemNum(hdr, k + 1))
  return out
}

describe('runtime-lists add/grow', () => {
  test('first add allocates cap 16', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    expect(e.$listLength(hdr)).toBe(0)
    e.$listAdd(hdr, numVal(42))
    expect(e.$listLength(hdr)).toBe(1)
    const h = header(e, hdr)
    expect(h.len).toBe(1)
    expect(h.cap).toBe(16)
    expect(h.dataPtr).not.toBe(0)
    expect(e.$listItemNum(hdr, 1)).toBe(numVal(42))
  })

  test('grows 16 -> 32 -> 64 while preserving elements', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (let k = 1; k <= 16; k++) e.$listAdd(hdr, numVal(k * 10))
    expect(header(e, hdr).cap).toBe(16)
    expect(e.$listLength(hdr)).toBe(16)
    e.$listAdd(hdr, numVal(170))
    const h17 = header(e, hdr)
    expect(h17.cap).toBe(32)
    expect(h17.len).toBe(17)
    for (let k = 1; k <= 16; k++) expect(e.$listItemNum(hdr, k)).toBe(numVal(k * 10))
    expect(e.$listItemNum(hdr, 17)).toBe(numVal(170))
    for (let k = 18; k <= 32; k++) e.$listAdd(hdr, numVal(k))
    expect(header(e, hdr).cap).toBe(32)
    e.$listAdd(hdr, numVal(999))
    expect(header(e, hdr).cap).toBe(64)
    expect(e.$listLength(hdr)).toBe(33)
    expect(e.$listItemNum(hdr, 33)).toBe(numVal(999))
    expect(e.$listItemNum(hdr, 1)).toBe(numVal(10))
  })

  test('stores raw i64 values including tag singletons', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    e.$listAdd(hdr, VAL_EMPTY_STR)
    e.$listAdd(hdr, VAL_NAN)
    e.$listAdd(hdr, numVal(-0))
    expect(e.$listItemNum(hdr, 1)).toBe(VAL_EMPTY_STR)
    expect(e.$listItemNum(hdr, 2)).toBe(VAL_NAN)
    expect(e.$listItemNum(hdr, 3)).toBe(numVal(-0))
  })
})

describe('runtime-lists clear/reuse', () => {
  test('clear keeps dataPtr and cap for zero-alloc reuse', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (let k = 0; k < 5; k++) e.$listAdd(hdr, numVal(k))
    const before = header(e, hdr)
    e.$listClear(hdr)
    const after = header(e, hdr)
    expect(after.len).toBe(0)
    expect(e.$listLength(hdr)).toBe(0)
    expect(after.dataPtr).toBe(before.dataPtr)
    expect(after.cap).toBe(before.cap)
    // reuse: no growth needed
    e.$listAdd(hdr, numVal(7))
    const reused = header(e, hdr)
    expect(reused.dataPtr).toBe(before.dataPtr)
    expect(reused.cap).toBe(before.cap)
    expect(e.$listItemNum(hdr, 1)).toBe(numVal(7))
  })

  test('clear on empty list is a no-op', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    e.$listClear(hdr)
    expect(header(e, hdr)).toEqual({ dataPtr: 0, len: 0, cap: 0, reserved: 0 })
  })
})

describe('runtime-lists item/replace', () => {
  test('item is 1-based; out-of-bounds returns VAL_EMPTY_STR', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    expect(e.$listItemNum(hdr, 1)).toBe(VAL_EMPTY_STR)
    for (const v of [10, 20, 30]) e.$listAdd(hdr, numVal(v))
    expect(e.$listItemNum(hdr, 1)).toBe(numVal(10))
    expect(e.$listItemNum(hdr, 2)).toBe(numVal(20))
    expect(e.$listItemNum(hdr, 3)).toBe(numVal(30))
    for (const bad of [0, -1, -100, 4, 5, 100, 1e15, Infinity, -Infinity, NaN]) {
      expect(e.$listItemNum(hdr, bad)).toBe(VAL_EMPTY_STR)
    }
  })

  test('fractional indices use Math.floor', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (const v of [10, 20, 30]) e.$listAdd(hdr, numVal(v))
    expect(e.$listItemNum(hdr, 1.9)).toBe(numVal(10))
    expect(e.$listItemNum(hdr, 2.1)).toBe(numVal(20))
    expect(e.$listItemNum(hdr, 2.999)).toBe(numVal(20))
    expect(e.$listItemNum(hdr, 0.9)).toBe(VAL_EMPTY_STR)
    expect(e.$listItemNum(hdr, 3.0)).toBe(numVal(30))
  })

  test('replace stores in range, ignores out-of-range', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (const v of [1, 2, 3]) e.$listAdd(hdr, numVal(v))
    e.$listReplaceNum(hdr, 2, numVal(99))
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(1), numVal(99), numVal(3)].map(String))
    // fractional floor
    e.$listReplaceNum(hdr, 1.7, numVal(11))
    expect(e.$listItemNum(hdr, 1)).toBe(numVal(11))
    // out-of-bounds: no change
    const before = itemsOf(e, hdr)
    for (const bad of [0, -1, 4, 100, NaN, Infinity]) {
      e.$listReplaceNum(hdr, bad, numVal(12345))
    }
    expect(itemsOf(e, hdr).map(String)).toEqual(before.map(String))
    expect(e.$listLength(hdr)).toBe(3)
  })
})

describe('runtime-lists delete', () => {
  test('delete middle/first/last shifts left', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (const v of [1, 2, 3, 4]) e.$listAdd(hdr, numVal(v))
    e.$listDeleteNum(hdr, 2)
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(1), numVal(3), numVal(4)].map(String))
    e.$listDeleteNum(hdr, 1)
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(3), numVal(4)].map(String))
    e.$listDeleteNum(hdr, 2)
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(3)].map(String))
    e.$listDeleteNum(hdr, 1)
    expect(e.$listLength(hdr)).toBe(0)
    expect(e.$listItemNum(hdr, 1)).toBe(VAL_EMPTY_STR)
  })

  test('delete out-of-bounds and NaN/fractional handling', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (const v of [1, 2, 3]) e.$listAdd(hdr, numVal(v))
    const before = itemsOf(e, hdr)
    for (const bad of [0, -1, 4, 99, NaN, Infinity, -Infinity]) {
      e.$listDeleteNum(hdr, bad)
    }
    expect(itemsOf(e, hdr).map(String)).toEqual(before.map(String))
    // fractional floors: 1.9 -> delete index 1
    e.$listDeleteNum(hdr, 1.9)
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(2), numVal(3)].map(String))
  })
})

describe('runtime-lists insert', () => {
  test('insert at beginning/middle/end', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    // insert into empty at 1
    e.$listInsertNum(hdr, 1, numVal(10))
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(10)].map(String))
    // insert at end (len + 1)
    e.$listInsertNum(hdr, 2, numVal(30))
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(10), numVal(30)].map(String))
    // insert in middle
    e.$listInsertNum(hdr, 2, numVal(20))
    expect(itemsOf(e, hdr).map(String)).toEqual([numVal(10), numVal(20), numVal(30)].map(String))
    // insert at beginning
    e.$listInsertNum(hdr, 1, numVal(5))
    expect(itemsOf(e, hdr).map(String)).toEqual(
      [numVal(5), numVal(10), numVal(20), numVal(30)].map(String),
    )
  })

  test('insert out-of-bounds is a no-op', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (const v of [1, 2]) e.$listAdd(hdr, numVal(v))
    const before = itemsOf(e, hdr)
    for (const bad of [0, -1, 4, 5, 100, NaN, Infinity, -Infinity]) {
      e.$listInsertNum(hdr, bad, numVal(999))
    }
    expect(itemsOf(e, hdr).map(String)).toEqual(before.map(String))
    // fractional: 1.5 floors to 1 -> valid insert at front
    e.$listInsertNum(hdr, 1.5, numVal(0))
    expect(itemsOf(e, hdr).map(String)).toEqual(
      [numVal(0), numVal(1), numVal(2)].map(String),
    )
  })

  test('insert grows capacity when full', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (let k = 1; k <= 16; k++) e.$listAdd(hdr, numVal(k))
    expect(header(e, hdr).cap).toBe(16)
    e.$listInsertNum(hdr, 1, numVal(0))
    const h = header(e, hdr)
    expect(h.cap).toBe(32)
    expect(h.len).toBe(17)
    expect(e.$listItemNum(hdr, 1)).toBe(numVal(0))
    expect(e.$listItemNum(hdr, 2)).toBe(numVal(1))
    expect(e.$listItemNum(hdr, 17)).toBe(numVal(16))
  })
})

describe('runtime-lists indexOf/contains', () => {
  function strVal(e: ListExports, s: string): bigint {
    if (s === '') return VAL_EMPTY_STR
    const size = wstrByteSizeFor(s)
    const ptr = e.$alloc(size)
    writeWStr(e.memory, ptr, s)
    return encodeStrPtrValue(ptr)
  }

  test('empty list returns 0 / 0', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    expect(e.$listIndexOf(hdr, numVal(1))).toBe(0)
    expect(e.$listIndexOf(hdr, VAL_EMPTY_STR)).toBe(0)
    expect(e.$listContains(hdr, numVal(1))).toBe(0)
    expect(e.$listContains(hdr, VAL_EMPTY_STR)).toBe(0)
  })

  test('numbers use 1-based index; missing returns 0', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (const v of [10, 20, 30]) e.$listAdd(hdr, numVal(v))
    expect(e.$listIndexOf(hdr, numVal(10))).toBe(1)
    expect(e.$listIndexOf(hdr, numVal(20))).toBe(2)
    expect(e.$listIndexOf(hdr, numVal(30))).toBe(3)
    expect(e.$listIndexOf(hdr, numVal(99))).toBe(0)
    expect(e.$listIndexOf(hdr, numVal(10.5))).toBe(0)
    expect(e.$listContains(hdr, numVal(20))).toBe(1)
    expect(e.$listContains(hdr, numVal(99))).toBe(0)
  })

  test('-0 matches +0 via numeric equality', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    e.$listAdd(hdr, numVal(0))
    expect(e.$listItemNum(hdr, 1)).toBe(numVal(0))
    // Different bit patterns, same numeric value.
    expect(numVal(-0) === numVal(0)).toBe(false)
    expect(e.$listIndexOf(hdr, numVal(-0))).toBe(1)
    expect(e.$listContains(hdr, numVal(-0))).toBe(1)
    const hdr2 = newList(e)
    e.$listAdd(hdr2, numVal(-0))
    expect(e.$listIndexOf(hdr2, numVal(0))).toBe(1)
    expect(e.$listContains(hdr2, numVal(0))).toBe(1)
  })

  test('strings are case-insensitive', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    e.$listAdd(hdr, strVal(e, 'Hello'))
    e.$listAdd(hdr, strVal(e, 'World'))
    expect(e.$listIndexOf(hdr, strVal(e, 'hello'))).toBe(1)
    expect(e.$listIndexOf(hdr, strVal(e, 'HELLO'))).toBe(1)
    expect(e.$listIndexOf(hdr, strVal(e, 'world'))).toBe(2)
    expect(e.$listIndexOf(hdr, strVal(e, 'WORLD'))).toBe(2)
    expect(e.$listIndexOf(hdr, strVal(e, 'xyz'))).toBe(0)
    expect(e.$listContains(hdr, strVal(e, 'hElLo'))).toBe(1)
    expect(e.$listContains(hdr, strVal(e, 'missing'))).toBe(0)
  })

  test('numeric strings match numbers via valCompare', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    e.$listAdd(hdr, numVal(10))
    expect(e.$listIndexOf(hdr, strVal(e, '10'))).toBe(1)
    expect(e.$listContains(hdr, strVal(e, '10'))).toBe(1)
    const hdr2 = newList(e)
    e.$listAdd(hdr2, strVal(e, '10'))
    expect(e.$listIndexOf(hdr2, numVal(10))).toBe(1)
    expect(e.$listContains(hdr2, numVal(10))).toBe(1)
  })

  test('missing items return 0 / 0', async () => {
    const { e } = await setup()
    const hdr = newList(e)
    for (const v of [1, 2, 3]) e.$listAdd(hdr, numVal(v))
    expect(e.$listIndexOf(hdr, numVal(4))).toBe(0)
    expect(e.$listIndexOf(hdr, strVal(e, 'nope'))).toBe(0)
    expect(e.$listContains(hdr, numVal(4))).toBe(0)
    expect(e.$listContains(hdr, strVal(e, 'nope'))).toBe(0)
  })

  test('indexOf without valCompare falls back to exact/numeric equality', async () => {
    const b = new WasmModuleBuilder()
    const core = emitRuntimeCore(b, { initialHeapPtr: 1024 })
    emitRuntimeLists(b, { alloc: core.alloc, valToNumber: core.valToNumber })
    const bytes = b.build()
    expect(WebAssembly.validate(bytes)).toBe(true)
    const { instance } = await WebAssembly.instantiate(bytes)
    const e = instance.exports as unknown as ListExports
    const hdr = newList(e)
    e.$listAdd(hdr, numVal(5))
    e.$listAdd(hdr, numVal(0))
    expect(e.$listIndexOf(hdr, numVal(5))).toBe(1)
    expect(e.$listIndexOf(hdr, numVal(-0))).toBe(2)
    expect(e.$listContains(hdr, numVal(5))).toBe(1)
    expect(e.$listContains(hdr, numVal(999))).toBe(0)
  })
})
