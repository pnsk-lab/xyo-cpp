// NaN-boxed 64-bit `Value` ABI + WASM linear-memory `WStr` layout.
//
// Mirrors `../xyo-cpp/src/core/value.hpp` (tag space) with the WASM-side
// string representation described here (16-byte header, 8-byte aligned).
//
// ```text
// 64-bit Value (bigint / WASM i64):
//   (v>>48) < 0x7FF8                        -> IEEE-754 f64 number
//   (v>>48) == 0x7FF8                       -> tag space (payload 0..4)
//   (v>>48) == 0x7FF9                       -> heap string pointer (low 32 bits)
//   (v>>48) == 0x7FFA                       -> packed color (low 24 bits = RGB)
// ```
//
// ```text
// WStr in WASM linear memory (all integers little-endian):
//   Flat WStr (16-byte header, 8-byte aligned):
//   +0  u32  len   (UTF-16 code units)
//   +4  u32  flags (bit0 LATIN1, bit1 NUM_CACHED, bits2..3 numState)
//   +8  f64  numCache
//   +16 u8[len] (Latin-1) or u16[len] LE (otherwise), zero-padded to 8 bytes
//   Cons WStr (32 bytes, 8-byte aligned, WSTR_FLAG_CONS):
//   +0  u32  len   (total UTF-16 code units = left.len + right.len)
//   +4  u32  flags (WSTR_FLAG_CONS, plus LATIN1 if BOTH sides Latin-1,
//   |             plus numCache flags)
//   +8  f64  numCache
//   +16 i32  leftPtr  (WASM ptr to left WStr)
//   +20 i32  rightPtr (WASM ptr to right WStr)
//   +24 i32  flatPtr  (0 if not yet flattened; else ptr to flat WStr)
//   +28 i32  reserved (0)
// ```

import type { ScratchValue } from '../runtime/cast'

export const TAG_BASE = 0x7ff8_0000_0000_0000n
export const TAG_STR = 0x7ff9_0000_0000_0000n
export const TAG_COLOR = 0x7ffa_0000_0000_0000n

export const VAL_NAN = 0x7ff8_0000_0000_0000n
export const VAL_FALSE = 0x7ff8_0000_0000_0001n
export const VAL_TRUE = 0x7ff8_0000_0000_0002n
export const VAL_EMPTY_STR = 0x7ff8_0000_0000_0003n
export const VAL_UNDEFINED = 0x7ff8_0000_0000_0004n

/** Mask for the low 32 bits holding a WASM linear-memory pointer. */
export const PTR_MASK = 0xffff_ffffn
/** Mask for the low 24 bits holding packed RGB. */
export const COLOR_MASK = 0xff_ffffn
/** Top-16-bit tag-space discriminator, matching `Value::isNumber`. */
const TAG_SPACE_PREFIX = 0x7ff8n
const TOP_TAG_MASK = 0xfff8n

export const WSTR_HEADER_BYTES = 16
export const WSTR_ALIGN = 8

export const WSTR_FLAG_LATIN1 = 0x1
export const WSTR_FLAG_NUM_CACHED = 0x2
export const WSTR_NUM_STATE_SHIFT = 2
export const WSTR_NUM_STATE_MASK = 0xc
export const WSTR_FLAG_CONS = 1 << 4
export const WSTR_CONS_BYTES = 32
export const WSTR_OFF_LEFT = 16
export const WSTR_OFF_RIGHT = 20
export const WSTR_OFF_FLAT = 24
export const WSTR_OFF_RESERVED = 28

/** `numState` field values (bits 2..3 of `flags`). */
export const WSTR_NUM_UNCACHED = 0
export const WSTR_NUM_NUMBER = 1
export const WSTR_NUM_NAN = 2
export const WSTR_NUM_WHITESPACE_ZERO = 3

/** Pre-populated small-integer string table range (`xyo-cpp`-style). */
export const SMALL_INT_MIN = -128
export const SMALL_INT_MAX = 1023
export const SMALL_INT_COUNT = SMALL_INT_MAX - SMALL_INT_MIN + 1
/** Flags for cached small-int WStrs: LATIN1 | NUM_CACHED | (NUMBER << SHIFT) = 7. */
export const SMALL_INT_WSTR_FLAGS =
  WSTR_FLAG_LATIN1 | WSTR_FLAG_NUM_CACHED | (WSTR_NUM_NUMBER << WSTR_NUM_STATE_SHIFT)

const f64Scratch = new DataView(new ArrayBuffer(8))

function f64ToBits(value: number): bigint {
  f64Scratch.setFloat64(0, value, true)
  return f64Scratch.getBigUint64(0, true)
}

function bitsToF64(bits: bigint): number {
  f64Scratch.setBigUint64(0, BigInt.asUintN(64, bits), true)
  return f64Scratch.getFloat64(0, true)
}

export function alignUp8(value: number): number {
  if (!Number.isInteger(value) || value < 0) {
    throw new RangeError(`alignUp8 expects a non-negative integer: ${value}`)
  }
  return (value + 7) & ~7
}

function assertU32(value: number, label: string): void {
  if (!Number.isInteger(value) || value < 0 || value > 0xffff_ffff) {
    throw new RangeError(`${label} must be a u32: ${value}`)
  }
}

/** True when every UTF-16 code unit fits in a Latin-1 byte. */
export function isLatin1Encodable(str: string): boolean {
  for (let i = 0; i < str.length; i++) {
    if (str.charCodeAt(i) > 0xff) return false
  }
  return true
}

/** Total WStr footprint (header + payload, padded to 8 bytes). */
export function wstrByteSize(len: number, latin1: boolean): number {
  if (!Number.isInteger(len) || len < 0) {
    throw new RangeError(`wstrByteSize len must be a non-negative integer: ${len}`)
  }
  return alignUp8(WSTR_HEADER_BYTES + (latin1 ? len : len * 2))
}

/** Total WStr footprint for a JS string. */
export function wstrByteSizeFor(str: string): number {
  return wstrByteSize(str.length, isLatin1Encodable(str))
}

/** Encode an f64 number; every NaN canonicalizes to `VAL_NAN`. */
export function encodeNumberValue(value: number): bigint {
  if (typeof value !== 'number') throw new TypeError(`encodeNumberValue expects a number: ${value}`)
  if (Number.isNaN(value)) return VAL_NAN
  return f64ToBits(value)
}

export function encodeBoolValue(value: boolean): bigint {
  return value ? VAL_TRUE : VAL_FALSE
}

/** Encode a WASM linear-memory pointer as a tagged string value. */
export function encodeStrPtrValue(ptr: number): bigint {
  assertU32(ptr, 'string pointer')
  return TAG_STR | (BigInt(ptr) & PTR_MASK)
}

export function encodeColorValue(r: number, g: number, b: number): bigint {
  for (const [channel, label] of [
    [r, 'r'],
    [g, 'g'],
    [b, 'b'],
  ] as const) {
    if (!Number.isInteger(channel) || channel < 0 || channel > 255) {
      throw new RangeError(`color channel ${label} must be 0..255: ${channel}`)
    }
  }
  return TAG_COLOR | (BigInt(r) << 16n) | (BigInt(g) << 8n) | BigInt(b)
}

/** Port of `Value::isNumber`: everything outside tag space, plus `kNan`. */
export function isNumberValue(bits: bigint): boolean {
  const b = BigInt.asUintN(64, bits)
  if (b === VAL_NAN) return true
  return ((b >> 48n) & TOP_TAG_MASK) !== TAG_SPACE_PREFIX
}

/** Port of `Value::isString`: `TAG_STR` pointers plus the `""` singleton. */
export function isStringValue(bits: bigint): boolean {
  const b = BigInt.asUintN(64, bits)
  return (b >> 48n) === 0x7ff9n || b === VAL_EMPTY_STR
}

export function isBoolValue(bits: bigint): boolean {
  const b = BigInt.asUintN(64, bits)
  return b === VAL_FALSE || b === VAL_TRUE
}

export function isColorValue(bits: bigint): boolean {
  return (BigInt.asUintN(64, bits) >> 48n) === 0x7ffan
}

export function isUndefinedValue(bits: bigint): boolean {
  return BigInt.asUintN(64, bits) === VAL_UNDEFINED
}

export function isEmptyStrValue(bits: bigint): boolean {
  return BigInt.asUintN(64, bits) === VAL_EMPTY_STR
}

export function isNaNValue(bits: bigint): boolean {
  return BigInt.asUintN(64, bits) === VAL_NAN
}

/** Reinterpret tagged bits as f64 (call only after `isNumberValue`). */
export function decodeNumberValue(bits: bigint): number {
  return bitsToF64(BigInt.asUintN(64, bits))
}

/** Extract the low-32-bit WASM pointer (call only after `isStringValue` + not empty). */
export function decodeStrPtr(bits: bigint): number {
  return Number(BigInt.asUintN(64, bits) & PTR_MASK)
}

/** Extract packed `{ r, g, b }` (call only after `isColorValue`). */
export function decodeColorValue(bits: bigint): { r: number; g: number; b: number } {
  const rgb = Number(BigInt.asUintN(64, bits) & COLOR_MASK)
  return { r: (rgb >> 16) & 0xff, g: (rgb >> 8) & 0xff, b: rgb & 0xff }
}

export interface PooledString {
  /** WASM linear-memory address of the `WStr` header. */
  ptr: number
  /** NaN-boxed `TAG_STR` value (or `VAL_EMPTY_STR` for `""`). */
  value: bigint
}

function encodeWStrInto(
  out: number[],
  str: string,
): { latin1: boolean; alignedSize: number } {
  const latin1 = isLatin1Encodable(str)
  const len = str.length
  const header = new DataView(new ArrayBuffer(WSTR_HEADER_BYTES))
  header.setUint32(0, len, true)
  header.setUint32(4, latin1 ? WSTR_FLAG_LATIN1 : 0, true)
  header.setFloat64(8, 0, true)
  for (let i = 0; i < WSTR_HEADER_BYTES; i++) out.push(header.getUint8(i))
  if (latin1) {
    for (let i = 0; i < len; i++) out.push(str.charCodeAt(i) & 0xff)
  } else {
    for (let i = 0; i < len; i++) {
      const unit = str.charCodeAt(i)
      out.push(unit & 0xff, (unit >> 8) & 0xff)
    }
  }
  const alignedSize = wstrByteSize(len, latin1)
  const payloadBytes = alignedSize - WSTR_HEADER_BYTES
  const written = latin1 ? len : len * 2
  for (let i = written; i < payloadBytes; i++) out.push(0)
  return { latin1, alignedSize }
}

/**
 * Packs compile-time constant strings into one `Uint8Array` data segment.
 *
 * Pre-populated with `"true"`, `"false"`, `"NaN"`, `"Infinity"`,
 * `"-Infinity"`, and the single-char ASCII 0..127 table. Identical strings
 * are deduplicated to a single `WStr`. `""` maps to `VAL_EMPTY_STR`
 * without consuming bytes.
 */
export class WasmStaticStringPool {
  readonly base: number
  readonly #bytes: number[] = []
  readonly #entries = new Map<string, PooledString>()
  /** Base address of the `i32[SMALL_INT_COUNT]` static pointer table (undefined until `internSmallInts()`). */
  smallIntTableBase: number | undefined = undefined

  constructor(baseOffset = 0, opts: { smallInts?: boolean } = {}) {
    assertU32(baseOffset, 'baseOffset')
    this.base = alignUp8(baseOffset)
    for (const s of ['true', 'false', 'NaN', 'Infinity', '-Infinity']) this.intern(s)
    for (let code = 0; code < 128; code++) this.intern(String.fromCharCode(code))
    if (opts.smallInts) this.internSmallInts()
  }

  get byteLength(): number {
    return this.#bytes.length
  }

  /** Copy of the packed data segment payload (place at `base`). */
  get bytes(): Uint8Array {
    return Uint8Array.from(this.#bytes)
  }

  get size(): number {
    return this.#entries.size
  }

  lookup(str: string): PooledString | undefined {
    return this.#entries.get(str)
  }

  has(str: string): boolean {
    return this.#entries.has(str)
  }

  entries(): IterableIterator<[string, PooledString]> {
    return this.#entries.entries()
  }

  intern(str: string): PooledString {
    if (typeof str !== 'string') throw new TypeError(`intern expects a string: ${str}`)
    const existing = this.#entries.get(str)
    if (existing) return existing
    if (str === '') {
      const entry: PooledString = { ptr: 0, value: VAL_EMPTY_STR }
      this.#entries.set(str, entry)
      return entry
    }
    const ptr = this.base + this.#bytes.length
    assertU32(ptr, 'string pool pointer')
    const before = this.#bytes.length
    encodeWStrInto(this.#bytes, str)
    if (this.#bytes.length - before !== wstrByteSizeFor(str)) {
      throw new Error('internal error: WStr size mismatch')
    }
    const entry: PooledString = { ptr, value: encodeStrPtrValue(ptr) }
    this.#entries.set(str, entry)
    return entry
  }

  /**
   * Intern small integers `SMALL_INT_MIN..SMALL_INT_MAX` (1152 entries) and
   * append an `i32[SMALL_INT_COUNT]` pointer table. Each `WStr` carries
   * `SMALL_INT_WSTR_FLAGS` with `numCache` pre-seeded to its integer value.
   * Idempotent: returns the existing table base on repeat calls.
   */
  internSmallInts(): number {
    if (this.smallIntTableBase !== undefined) return this.smallIntTableBase
    const ptrs: number[] = []
    const f64buf = new DataView(new ArrayBuffer(8))
    for (let i = SMALL_INT_MIN; i <= SMALL_INT_MAX; i++) {
      const s = String(i)
      const existing = this.#entries.get(s)
      if (existing !== undefined && existing.ptr !== 0) {
        const off = existing.ptr - this.base
        this.#bytes[off + 4] = SMALL_INT_WSTR_FLAGS & 0xff
        this.#bytes[off + 5] = 0
        this.#bytes[off + 6] = 0
        this.#bytes[off + 7] = 0
        f64buf.setFloat64(0, i, true)
        for (let k = 0; k < 8; k++) this.#bytes[off + 8 + k] = f64buf.getUint8(k)
        ptrs.push(existing.ptr)
        continue
      }
      const ptr = this.base + this.#bytes.length
      assertU32(ptr, 'string pool pointer')
      const header = new DataView(new ArrayBuffer(WSTR_HEADER_BYTES))
      header.setUint32(0, s.length, true)
      header.setUint32(4, SMALL_INT_WSTR_FLAGS, true)
      header.setFloat64(8, i, true)
      for (let k = 0; k < WSTR_HEADER_BYTES; k++) this.#bytes.push(header.getUint8(k))
      for (let k = 0; k < s.length; k++) this.#bytes.push(s.charCodeAt(k) & 0xff)
      const alignedSize = wstrByteSize(s.length, true)
      const written = WSTR_HEADER_BYTES + s.length
      for (let k = written; k < alignedSize; k++) this.#bytes.push(0)
      const entry: PooledString = { ptr, value: encodeStrPtrValue(ptr) }
      this.#entries.set(s, entry)
      ptrs.push(ptr)
    }
    const tableBase = this.base + this.#bytes.length
    assertU32(tableBase, 'small int table base')
    for (const ptr of ptrs) {
      this.#bytes.push(ptr & 0xff, (ptr >>> 8) & 0xff, (ptr >>> 16) & 0xff, (ptr >>> 24) & 0xff)
    }
    this.smallIntTableBase = tableBase
    return tableBase
  }

  /** Pointer to the pre-populated `WStr` for `n`, or `undefined` when out of range / not interned. */
  smallIntPtr(n: number): number | undefined {
    if (this.smallIntTableBase === undefined) return undefined
    if (!Number.isInteger(n) || n < SMALL_INT_MIN || n > SMALL_INT_MAX) return undefined
    const off = this.smallIntTableBase - this.base + (n - SMALL_INT_MIN) * 4
    const b = this.#bytes
    return (b[off]! | (b[off + 1]! << 8) | (b[off + 2]! << 16) | (b[off + 3]! << 24)) >>> 0
  }
}

function memoryBytes(memory: WebAssembly.Memory): Uint8Array {
  return new Uint8Array(memory.buffer)
}

function checkRange(memory: WebAssembly.Memory, ptr: number, size: number): void {
  assertU32(ptr, 'ptr')
  if (!Number.isInteger(size) || size < 0) throw new RangeError(`size must be >= 0: ${size}`)
  if (ptr + size > memory.buffer.byteLength) {
    throw new RangeError(`WStr [${ptr}, ${ptr + size}) exceeds memory (${memory.buffer.byteLength})`)
  }
}

/** Total footprint of the `WStr` at `ptr` (32 for Cons, else flat size). */
export function wstrByteSizeAt(memory: WebAssembly.Memory, ptr: number): number {
  checkRange(memory, ptr, WSTR_HEADER_BYTES)
  const view = new DataView(memory.buffer)
  const flags = view.getUint32(ptr + 4, true)
  if ((flags & WSTR_FLAG_CONS) !== 0) {
    checkRange(memory, ptr, WSTR_CONS_BYTES)
    return WSTR_CONS_BYTES
  }
  const len = view.getUint32(ptr, true)
  const latin1 = (flags & WSTR_FLAG_LATIN1) !== 0
  const size = wstrByteSize(len, latin1)
  checkRange(memory, ptr, size)
  return size
}

/** Decode one flat (non-Cons) leaf payload to a JS string. */
function readFlatWStrPayload(
  bytes: Uint8Array,
  start: number,
  len: number,
  latin1: boolean,
): string {
  if (latin1) {
    let out = ''
    for (let i = 0; i < len; i++) out += String.fromCharCode(bytes[start + i]!)
    return out
  }
  const units = new Array<number>(len)
  for (let i = 0; i < len; i++) {
    units[i] = bytes[start + i * 2]! | (bytes[start + i * 2 + 1]! << 8)
  }
  let out = ''
  const CHUNK = 8192
  for (let i = 0; i < units.length; i += CHUNK) {
    out += String.fromCharCode(...units.slice(i, i + CHUNK))
  }
  return out
}

/** Read a `WStr` at `ptr` and decode it to a JS string. */
export function readWStr(memory: WebAssembly.Memory, ptr: number): string {
  checkRange(memory, ptr, WSTR_HEADER_BYTES)
  const view = new DataView(memory.buffer)
  const flags = view.getUint32(ptr + 4, true)
  if ((flags & WSTR_FLAG_CONS) === 0) {
    const len = view.getUint32(ptr, true)
    const latin1 = (flags & WSTR_FLAG_LATIN1) !== 0
    const payloadBytes = latin1 ? len : len * 2
    checkRange(memory, ptr, WSTR_HEADER_BYTES + payloadBytes)
    return readFlatWStrPayload(memoryBytes(memory), ptr + WSTR_HEADER_BYTES, len, latin1)
  }
  // Cons (rope) node: iterative DFS without recursion. Reads `flatPtr` when
  // materialized, else walks left/right. Order: left subtree before right.
  const stack: number[] = [ptr >>> 0]
  const parts: string[] = []
  while (stack.length > 0) {
    const cur = stack.pop()! >>> 0
    checkRange(memory, cur, WSTR_HEADER_BYTES)
    const curView = new DataView(memory.buffer)
    const curFlags = curView.getUint32(cur + 4, true)
    if ((curFlags & WSTR_FLAG_CONS) !== 0) {
      checkRange(memory, cur, WSTR_CONS_BYTES)
      const flatPtr = curView.getUint32(cur + WSTR_OFF_FLAT, true) >>> 0
      if (flatPtr !== 0) {
        stack.push(flatPtr)
        continue
      }
      const leftPtr = curView.getUint32(cur + WSTR_OFF_LEFT, true) >>> 0
      const rightPtr = curView.getUint32(cur + WSTR_OFF_RIGHT, true) >>> 0
      stack.push(rightPtr)
      stack.push(leftPtr)
      continue
    }
    const len = curView.getUint32(cur, true)
    const latin1 = (curFlags & WSTR_FLAG_LATIN1) !== 0
    checkRange(memory, cur, WSTR_HEADER_BYTES + (latin1 ? len : len * 2))
    parts.push(readFlatWStrPayload(memoryBytes(memory), cur + WSTR_HEADER_BYTES, len, latin1))
  }
  return parts.join('')
}

/** Read a `WStr` header without decoding the payload. */
export function readWStrHeader(
  memory: WebAssembly.Memory,
  ptr: number,
): { len: number; flags: number; numCache: number } {
  checkRange(memory, ptr, WSTR_HEADER_BYTES)
  const view = new DataView(memory.buffer)
  return {
    len: view.getUint32(ptr, true),
    flags: view.getUint32(ptr + 4, true),
    numCache: view.getFloat64(ptr + 8, true),
  }
}

/**
 * Write `str` as a `WStr` at `ptr` (header + payload + zero padding).
 * Returns the aligned footprint so callers can bump-allocate.
 */
export function writeWStr(memory: WebAssembly.Memory, ptr: number, str: string): number {
  if (typeof str !== 'string') throw new TypeError(`writeWStr expects a string: ${str}`)
  const latin1 = isLatin1Encodable(str)
  const size = wstrByteSize(str.length, latin1)
  checkRange(memory, ptr, size)
  const view = new DataView(memory.buffer)
  view.setUint32(ptr, str.length, true)
  view.setUint32(ptr + 4, latin1 ? WSTR_FLAG_LATIN1 : 0, true)
  view.setFloat64(ptr + 8, 0, true)
  const bytes = memoryBytes(memory)
  const start = ptr + WSTR_HEADER_BYTES
  if (latin1) {
    for (let i = 0; i < str.length; i++) bytes[start + i] = str.charCodeAt(i) & 0xff
  } else {
    for (let i = 0; i < str.length; i++) {
      const unit = str.charCodeAt(i)
      bytes[start + i * 2] = unit & 0xff
      bytes[start + i * 2 + 1] = (unit >> 8) & 0xff
    }
  }
  bytes.fill(0, start + (latin1 ? str.length : str.length * 2), ptr + size)
  return size
}

function toCssHex(r: number, g: number, b: number): string {
  const hex = (n: number): string => n.toString(16).padStart(2, '0')
  return `#${hex(r)}${hex(g)}${hex(b)}`
}

/**
 * Decode tagged `bits` to a host `ScratchValue`.
 * Colors (absent from `ScratchValue`) surface as `"#rrggbb"` strings.
 */
export function decodeValueFromMemory(memory: WebAssembly.Memory, bits: bigint): ScratchValue {
  const b = BigInt.asUintN(64, bits)
  if (b === VAL_FALSE) return false
  if (b === VAL_TRUE) return true
  if (b === VAL_EMPTY_STR) return ''
  if (b === VAL_UNDEFINED) return undefined
  if (isColorValue(b)) {
    const { r, g, b: blue } = decodeColorValue(b)
    return toCssHex(r, g, blue)
  }
  if (isStringValue(b)) return readWStr(memory, decodeStrPtr(b))
  if (isNumberValue(b)) return decodeNumberValue(b)
  throw new RangeError(`unknown Value bits: 0x${b.toString(16)}`)
}

/**
 * Encode a host `ScratchValue` to tagged `bits`, allocating/writing a
 * `WStr` for non-empty strings. `null` maps to `VAL_UNDEFINED`.
 */
export function encodeValueToMemory(
  memory: WebAssembly.Memory,
  alloc: (bytes: number) => number,
  value: ScratchValue,
): bigint {
  if (typeof value === 'number') return encodeNumberValue(value)
  if (typeof value === 'boolean') return encodeBoolValue(value)
  if (typeof value === 'string') {
    if (value === '') return VAL_EMPTY_STR
    const size = wstrByteSizeFor(value)
    const ptr = alloc(size)
    assertU32(ptr, 'alloc() pointer')
    writeWStr(memory, ptr, value)
    return encodeStrPtrValue(ptr)
  }
  if (value === undefined || value === null) return VAL_UNDEFINED
  throw new TypeError(`unsupported ScratchValue: ${value}`)
}
