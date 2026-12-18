import { describe, expect, test } from 'bun:test'
import {
  PTR_MASK,
  TAG_BASE,
  TAG_COLOR,
  TAG_STR,
  VAL_EMPTY_STR,
  VAL_FALSE,
  VAL_NAN,
  VAL_TRUE,
  VAL_UNDEFINED,
  WSTR_CONS_BYTES,
  WSTR_FLAG_CONS,
  WSTR_FLAG_LATIN1,
  WSTR_HEADER_BYTES,
  WasmStaticStringPool,
  alignUp8,
  decodeColorValue,
  decodeNumberValue,
  decodeStrPtr,
  decodeValueFromMemory,
  encodeBoolValue,
  encodeColorValue,
  encodeNumberValue,
  encodeStrPtrValue,
  encodeValueToMemory,
  isBoolValue,
  isColorValue,
  isEmptyStrValue,
  isLatin1Encodable,
  isNaNValue,
  isNumberValue,
  isStringValue,
  isUndefinedValue,
  readWStr,
  readWStrHeader,
  wstrByteSize,
  wstrByteSizeAt,
  wstrByteSizeFor,
  writeWStr,
} from './value-abi'

function makeMemory(pages = 1): WebAssembly.Memory {
  return new WebAssembly.Memory({ initial: pages })
}

describe('constants', () => {
  test('tag and singleton values', () => {
    expect(TAG_BASE).toBe(0x7ff8_0000_0000_0000n)
    expect(TAG_STR).toBe(0x7ff9_0000_0000_0000n)
    expect(TAG_COLOR).toBe(0x7ffa_0000_0000_0000n)
    expect(VAL_NAN).toBe(0x7ff8_0000_0000_0000n)
    expect(VAL_FALSE).toBe(0x7ff8_0000_0000_0001n)
    expect(VAL_TRUE).toBe(0x7ff8_0000_0000_0002n)
    expect(VAL_EMPTY_STR).toBe(0x7ff8_0000_0000_0003n)
    expect(VAL_UNDEFINED).toBe(0x7ff8_0000_0000_0004n)
  })
})

describe('number bit helpers', () => {
  test('encode/decode round-trips', () => {
    for (const n of [0, -0, 1, -1, 0.5, 123.456, 1e300, -1e-300, Infinity, -Infinity]) {
      const bits = encodeNumberValue(n)
      expect(isNumberValue(bits)).toBe(true)
      const back = decodeNumberValue(bits)
      expect(Object.is(back, n)).toBe(true)
    }
  })

  test('raw NaNs canonicalize to VAL_NAN', () => {
    expect(encodeNumberValue(NaN)).toBe(VAL_NAN)
    expect(encodeNumberValue(Number('foo'))).toBe(VAL_NAN)
    // Non-canonical NaN payloads from the wire are still "number" per isNumber,
    // but fresh encodings always produce the canonical singleton.
    expect(isNumberValue(VAL_NAN)).toBe(true)
    expect(isNumberValue(0x7ff8_0000_0000_0005n)).toBe(false)
    expect(Number.isNaN(decodeNumberValue(VAL_NAN))).toBe(true)
  })

  test('tag-space payloads are not numbers', () => {
    expect(isNumberValue(VAL_FALSE)).toBe(false)
    expect(isNumberValue(VAL_TRUE)).toBe(false)
    expect(isNumberValue(VAL_EMPTY_STR)).toBe(false)
    expect(isNumberValue(VAL_UNDEFINED)).toBe(false)
    expect(isNumberValue(TAG_STR | 0x1234n)).toBe(false)
    expect(isNumberValue(TAG_COLOR | 0xffn)).toBe(false)
    // Plain doubles (incl. -Inf and max double) are numbers.
    expect(isNumberValue(encodeNumberValue(-Infinity))).toBe(true)
    expect(isNumberValue(0x7ff0_0000_0000_0000n)).toBe(true) // +Inf bits
    expect(isNumberValue(0xfff0_0000_0000_0000n)).toBe(true) // -Inf bits
  })
})

describe('bool/str/color predicates', () => {
  test('bool', () => {
    expect(encodeBoolValue(true)).toBe(VAL_TRUE)
    expect(encodeBoolValue(false)).toBe(VAL_FALSE)
    expect(isBoolValue(VAL_TRUE)).toBe(true)
    expect(isBoolValue(VAL_FALSE)).toBe(true)
    expect(isBoolValue(VAL_NAN)).toBe(false)
    expect(isBoolValue(encodeNumberValue(1))).toBe(false)
  })

  test('string pointer masking + decode', () => {
    const bits = encodeStrPtrValue(0x1234)
    expect(bits).toBe(TAG_STR | 0x1234n)
    expect(isStringValue(bits)).toBe(true)
    expect(isStringValue(VAL_EMPTY_STR)).toBe(true)
    expect(isStringValue(VAL_TRUE)).toBe(false)
    expect(decodeStrPtr(bits)).toBe(0x1234)
    expect(decodeStrPtr(TAG_STR | PTR_MASK)).toBe(0xffff_ffff)
    expect(() => encodeStrPtrValue(-1)).toThrow()
    expect(() => encodeStrPtrValue(0x1_0000_0000)).toThrow()
  })

  test('color round-trip', () => {
    const bits = encodeColorValue(0x12, 0x34, 0x56)
    expect(bits).toBe(TAG_COLOR | 0x123456n)
    expect(isColorValue(bits)).toBe(true)
    expect(isColorValue(VAL_TRUE)).toBe(false)
    expect(decodeColorValue(bits)).toEqual({ r: 0x12, g: 0x34, b: 0x56 })
    expect(() => encodeColorValue(256, 0, 0)).toThrow()
  })

  test('singletons', () => {
    expect(isNaNValue(VAL_NAN)).toBe(true)
    expect(isNaNValue(encodeNumberValue(1))).toBe(false)
    expect(isEmptyStrValue(VAL_EMPTY_STR)).toBe(true)
    expect(isUndefinedValue(VAL_UNDEFINED)).toBe(true)
    expect(isUndefinedValue(VAL_NAN)).toBe(false)
  })
})

describe('WStr helpers', () => {
  test('latin1 detection + sizes', () => {
    expect(isLatin1Encodable('hello')).toBe(true)
    expect(isLatin1Encodable('café')).toBe(true) // U+00E9 fits in a byte
    expect(isLatin1Encodable('あ')).toBe(false)
    expect(isLatin1Encodable('😀')).toBe(false)
    expect(WSTR_HEADER_BYTES).toBe(16)
    expect(wstrByteSize(0, true)).toBe(16)
    expect(wstrByteSize(4, true)).toBe(24) // 16 + 4 -> 24
    expect(wstrByteSize(4, false)).toBe(24) // 16 + 8 -> 24
    expect(wstrByteSize(1, true)).toBe(24) // 17 -> 24
    expect(wstrByteSizeFor('')).toBe(16)
    expect(alignUp8(17)).toBe(24)
  })

  test('write/read latin1 round-trip', () => {
    const mem = makeMemory()
    const size = writeWStr(mem, 0, 'hello')
    expect(size).toBe(24)
    const header = readWStrHeader(mem, 0)
    expect(header.len).toBe(5)
    expect(header.flags & WSTR_FLAG_LATIN1).toBe(1)
    expect(header.numCache).toBe(0)
    expect(readWStr(mem, 0)).toBe('hello')
    // Padding is zeroed.
    expect(new Uint8Array(mem.buffer).slice(16 + 5, 24)).toEqual(new Uint8Array(3))
  })

  test('write/read utf16 round-trip incl. surrogate pairs', () => {
    const mem = makeMemory()
    const s = 'あいう😀x'
    const units = s.length // UTF-16 code units
    const size = writeWStr(mem, 8, s)
    expect(size).toBe(wstrByteSize(units, false))
    expect(size % 8).toBe(0)
    const header = readWStrHeader(mem, 8)
    expect(header.len).toBe(units)
    expect(header.flags & WSTR_FLAG_LATIN1).toBe(0)
    expect(readWStr(mem, 8)).toBe(s)
  })

  test('empty + boundary checks', () => {
    const mem = makeMemory()
    expect(writeWStr(mem, 0, '')).toBe(16)
    expect(readWStr(mem, 0)).toBe('')
    expect(() => readWStr(mem, 65536)).toThrow()
    expect(() => writeWStr(mem, 65536, 'x')).toThrow()
  })
})

describe('WasmStaticStringPool', () => {
  test('pre-populated entries and dedup', () => {
    const pool = new WasmStaticStringPool(0)
    for (const s of ['true', 'false', 'NaN', 'Infinity', '-Infinity', 'a', 'Z', '0']) {
      const entry = pool.lookup(s)!
      expect(entry).toBeDefined()
      expect(entry.value).toBe(encodeStrPtrValue(entry.ptr))
    }
    const a = pool.intern('hello')
    const b = pool.intern('hello')
    expect(a).toEqual(b)
    expect(a.ptr % 8).toBe(0)
    // Empty string is the singleton, consumes no bytes.
    const before = pool.byteLength
    expect(pool.intern('')).toEqual({ ptr: 0, value: VAL_EMPTY_STR })
    expect(pool.byteLength).toBe(before)
  })

  test('single-char ASCII table covers 0..127', () => {
    const pool = new WasmStaticStringPool(1024)
    expect(pool.base).toBe(1024)
    for (let code = 0; code < 128; code++) {
      const ch = String.fromCharCode(code)
      const entry = pool.lookup(ch)
      expect(entry).toBeDefined()
      expect(entry!.ptr % 8).toBe(0)
    }
    expect(pool.lookup('あ')).toBeUndefined()
  })

  test('base offset alignment + 8-byte stride', () => {
    const pool = new WasmStaticStringPool(3) // unaligned base aligns up
    expect(pool.base).toBe(8)
    const first = pool.lookup('true')!
    expect(first.ptr).toBe(8)
    expect(first.ptr % 8).toBe(0)
    for (const [, entry] of pool.entries()) {
      if (entry.value === VAL_EMPTY_STR) continue
      expect(entry.ptr % 8).toBe(0)
    }
    expect(pool.byteLength % 8).toBe(0)
  })

  test('pool bytes decode through real memory', () => {
    const pool = new WasmStaticStringPool(64)
    pool.intern('hello')
    pool.intern('あいう')
    const mem = makeMemory()
    new Uint8Array(mem.buffer).set(pool.bytes, pool.base)
    expect(readWStr(mem, pool.lookup('hello')!.ptr)).toBe('hello')
    expect(readWStr(mem, pool.lookup('あいう')!.ptr)).toBe('あいう')
    expect(readWStr(mem, pool.lookup('Infinity')!.ptr)).toBe('Infinity')
    expect(readWStr(mem, pool.lookup('A')!.ptr)).toBe('A')
  })
})

describe('value <-> memory round-trip', () => {
  function bumpAllocator(mem: WebAssembly.Memory, start: number): (bytes: number) => number {
    let cursor = start
    return (bytes: number) => {
      const ptr = alignUp8(cursor)
      cursor = ptr + alignUp8(bytes)
      if (cursor > mem.buffer.byteLength) throw new RangeError('out of memory')
      return ptr
    }
  }

  test('numbers, bools, strings, undefined, null', () => {
    const mem = makeMemory()
    const alloc = bumpAllocator(mem, 0)
    const cases: Array<{ input: string | number | boolean | null | undefined; want: unknown }> = [
      { input: 42, want: 42 },
      { input: -0, want: -0 },
      { input: Infinity, want: Infinity },
      { input: NaN, want: NaN },
      { input: true, want: true },
      { input: false, want: false },
      { input: 'hi', want: 'hi' },
      { input: 'café', want: 'café' },
      { input: '日本語😀', want: '日本語😀' },
      { input: '', want: '' },
      { input: undefined, want: undefined },
      { input: null, want: undefined }, // null collapses to VAL_UNDEFINED
    ]
    for (const { input, want } of cases) {
      const bits = encodeValueToMemory(mem, alloc, input)
      const back = decodeValueFromMemory(mem, bits)
      if (typeof want === 'number' && Number.isNaN(want)) {
        expect(typeof back).toBe('number')
        expect(Number.isNaN(back as number)).toBe(true)
      } else if (typeof want === 'number' && Object.is(want, -0)) {
        expect(Object.is(back, -0)).toBe(true)
      } else {
        expect(back).toBe(want)
      }
    }
    // Empty string must not consume the bump allocator.
    const mem2 = makeMemory()
    let allocs = 0
    const counting = (bytes: number): number => {
      allocs++
      return bytes // never reached for ""
    }
    expect(encodeValueToMemory(mem2, counting, '')).toBe(VAL_EMPTY_STR)
    expect(allocs).toBe(0)
  })

  test('color decodes to css hex', () => {
    const mem = makeMemory()
    expect(decodeValueFromMemory(mem, encodeColorValue(255, 0, 128))).toBe('#ff0080')
  })

  test('unknown tag payload throws', () => {
    const mem = makeMemory()
    expect(() => decodeValueFromMemory(mem, TAG_BASE | 99n)).toThrow()
  })
})

describe('WSTR_FLAG_CONS rope', () => {
  function bump(memory: WebAssembly.Memory, start = 0): { alloc: (bytes: number) => number } {
    let cursor = start
    const alloc = (bytes: number): number => {
      cursor = alignUp8(cursor)
      const ptr = cursor
      cursor += alignUp8(bytes)
      while (cursor > memory.buffer.byteLength) memory.grow(1)
      return ptr
    }
    return { alloc }
  }

  function writeCons(
    memory: WebAssembly.Memory,
    ptr: number,
    len: number,
    latin1: boolean,
    leftPtr: number,
    rightPtr: number,
    flatPtr = 0,
  ): void {
    const view = new DataView(memory.buffer)
    view.setUint32(ptr, len, true)
    view.setUint32(ptr + 4, WSTR_FLAG_CONS | (latin1 ? WSTR_FLAG_LATIN1 : 0), true)
    view.setFloat64(ptr + 8, 0, true)
    view.setUint32(ptr + 16, leftPtr >>> 0, true)
    view.setUint32(ptr + 20, rightPtr >>> 0, true)
    view.setUint32(ptr + 24, flatPtr >>> 0, true)
    view.setUint32(ptr + 28, 0, true)
  }

  test('flag + size constants', () => {
    expect(WSTR_FLAG_CONS).toBe(16)
    expect(WSTR_CONS_BYTES).toBe(32)
  })

  test('wstrByteSizeAt distinguishes flat vs Cons', () => {
    const mem = makeMemory()
    const { alloc } = bump(mem)
    const flatPtr = alloc(32)
    writeWStr(mem, flatPtr, 'hello')
    expect(wstrByteSizeAt(mem, flatPtr)).toBe(wstrByteSizeFor('hello'))
    const left = alloc(32)
    writeWStr(mem, left, 'hello ')
    const right = alloc(32)
    writeWStr(mem, right, 'world')
    const cons = alloc(32)
    writeCons(mem, cons, 11, true, left, right)
    expect(wstrByteSizeAt(mem, cons)).toBe(32)
  })

  test('readWStr through flatPtr when materialized', () => {
    const mem = makeMemory()
    const { alloc } = bump(mem)
    const left = alloc(32)
    writeWStr(mem, left, 'hello ')
    const right = alloc(32)
    writeWStr(mem, right, 'world')
    const flat = alloc(64)
    writeWStr(mem, flat, 'hello world')
    const cons = alloc(32)
    writeCons(mem, cons, 11, true, left, right, flat)
    expect(readWStr(mem, cons)).toBe('hello world')
  })

  test('10000x left-leaning rope decodes iteratively without overflow', () => {
    const mem = makeMemory(64)
    const { alloc } = bump(mem)
    const leafA = alloc(32)
    writeWStr(mem, leafA, 'a')
    let root = leafA
    let len = 1
    // Seed to len 16 so every new node mirrors the WASM >=16 Cons path.
    let seed = ''
    while (seed.length < 15) seed += 'a'
    const seedPtr = alloc(64)
    writeWStr(mem, seedPtr, seed)
    root = seedPtr
    len = seed.length
    const N = 10000
    for (let i = 0; i < N; i++) {
      const cons = alloc(WSTR_CONS_BYTES)
      writeCons(mem, cons, len + 1, true, root, leafA)
      root = cons
      len += 1
    }
    const got = readWStr(mem, root)
    expect(got.length).toBe(len)
    expect(got).toBe(seed + 'a'.repeat(N))
    expect(wstrByteSizeAt(mem, root)).toBe(32)
    // Mixed-encoding Cons clears the Latin-1 bit and still decodes.
    const uniPtr = alloc(64)
    writeWStr(mem, uniPtr, '日本')
    const mixed = alloc(WSTR_CONS_BYTES)
    writeCons(mem, mixed, len + 2, false, root, uniPtr)
    const mixedText = readWStr(mem, mixed)
    expect(mixedText.slice(-2)).toBe('日本')
    expect(mixedText.length).toBe(len + 2)
    const hdr = readWStrHeader(mem, mixed)
    expect(hdr.flags & WSTR_FLAG_CONS).not.toBe(0)
    expect(hdr.flags & WSTR_FLAG_LATIN1).toBe(0)
  })
})
