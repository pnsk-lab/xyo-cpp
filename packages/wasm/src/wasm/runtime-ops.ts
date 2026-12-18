import { ValType, WasmModuleBuilder } from './encoder'
import * as E from './encoder'
import {
  TAG_BASE,
  TAG_STR,
  VAL_EMPTY_STR,
  VAL_FALSE,
  VAL_NAN,
  VAL_TRUE,
  VAL_UNDEFINED,
  WSTR_FLAG_CONS,
  WSTR_FLAG_LATIN1,
  WSTR_FLAG_NUM_CACHED,
  WSTR_HEADER_BYTES as WSTR_HEADER_SIZE,
  WSTR_NUM_NUMBER as WSTR_NUM_STATE_NUM,
  WSTR_NUM_NAN as WSTR_NUM_STATE_NAN,
  WSTR_NUM_STATE_MASK,
  WSTR_NUM_STATE_SHIFT,
  WSTR_NUM_WHITESPACE_ZERO as WSTR_NUM_STATE_WS_ZERO,
} from './value-abi'

/**
 * Pure-WASM Scratch string / comparison / math operations.
 *
 * This module emits seven self-contained WASM functions into a
 * {@link WasmModuleBuilder}. The emitted code only uses WASM linear memory,
 * locals, and four core helper functions supplied by the host module:
 *
 * - `$alloc(sizeBytes: i32) -> i32` — bump-allocates `sizeBytes` and returns
 *   the byte pointer.
 * - `$valToNumber(v: i64) -> f64` — Scratch `toNumber` semantics.
 * - `$parseStrToNum(ptr: i32) -> f64` — parses the `WStr` at `ptr` with JS
 *   `Number()` semantics, except empty / whitespace-only strings yield `0`
 *   with `numState == WSTR_NUM_STATE_WS_ZERO` (3). Updates `numCache` and
 *   `numState` in the 16-byte `WStr` header. Numeric ⟺
 *   `numState == WSTR_NUM_STATE_NUM` (1); `WSTR_NUM_STATE_NAN` (2) and
 *   `WSTR_NUM_STATE_WS_ZERO` (3) go to lexical comparison, matching
 *   Scratch `compare`.
 * - `$valToString(v: i64) -> i64` — converts any value to its string form,
 *   returning `VAL_EMPTY_STR` for `""`.
 *
 * Value representation (i64, see `value-abi.ts`):
 * - Plain numbers are raw f64 bits reinterpreted as i64.
 * - `VAL_NAN`, `VAL_FALSE`, `VAL_TRUE`, `VAL_EMPTY_STR`, `VAL_UNDEFINED`
 *   are tag-space singletons with top16 `0x7ff8`.
 * - Heap strings are `TAG_STR | ptr` (`(v >> 48) == 0x7ff9`).
 *
 * `WStr` heap layout (byte pointer from `$alloc`):
 * - `+0`: u32 code-unit length
 * - `+4`: u32 flags (`bit 0 = WSTR_FLAG_LATIN1`; 1 = Latin-1, 0 = UTF-16LE;
 *   `bit 1 = WSTR_FLAG_NUM_CACHED`; bits 2..3 = numState)
 * - `+8`: f64 numCache (initialized to 0.0 when allocating new `WStr`)
 * - `+16`: payload (`u8[len]` if Latin-1, `u16[len]` if UTF-16LE)
 */

export interface RuntimeCoreRefs {
  alloc: number
  valToNumber: number
  parseStrToNum: number
  valToString: number
}

export interface RuntimeOpsOptions {
  /**
   * Byte address of a pre-populated table of 128 consecutive little-endian
   * i64 boxed single-char string values (one per ASCII code). When provided,
   * `$strLetterOf` loads codes < 128 from the table instead of allocating.
   */
  asciiTableBase?: number
}

export interface RuntimeOpsRefs {
  strFlatten: number
  strConcat: number
  strLength: number
  strLetterOf: number
  strContains: number
  valCompare: number
  scratchMod: number
  scratchRound: number
}

const I32 = ValType.i32
const I64 = ValType.i64
const F64 = ValType.f64

// Top-16 tag-space prefix derived from TAG_BASE (0x7ff8) so the import is used.
const TOP_TAG_SPACE = Number((TAG_BASE >> 48n) & 0xffffn)
// Reference the non-numeric states so the imports are used; they intentionally
// fall through to the lexical path in `$valCompare`.
void WSTR_NUM_STATE_NAN
void WSTR_NUM_STATE_WS_ZERO
void VAL_UNDEFINED

type Body = number[]

function push(body: Body, ...frags: number[][]): void {
  for (const frag of frags) {
    for (let i = 0; i < frag.length; i++) body.push(frag[i]!)
  }
}

/** i64 string box of the i32 pointer held in `ptrLocal`. */
function emitBoxStr(ptrLocal: number): number[] {
  return [...E.i64Const(TAG_STR), ...E.localGet(ptrLocal), ...E.i64ExtendI32U(), ...E.i64Or()]
}

/**
 * Loads one code unit as i32. Stack-neutral fragment using locals:
 * `baseLocal` = WStr ptr, `encLocal` = flags word, `idxLocal` = unit index.
 * Tests `flags & WSTR_FLAG_LATIN1` (1 = Latin-1, 0 = UTF-16LE).
 */
function emitLoadUnit(baseLocal: number, encLocal: number, idxLocal: number): number[] {
  return [
    ...E.localGet(encLocal),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.if_(I32),
    // Latin-1: u8 at base + idx + 16.
    ...E.localGet(baseLocal),
    ...E.localGet(idxLocal),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load8U(0),
    ...E.else_(),
    // UTF-16LE: u16 at base + idx * 2 + 16.
    ...E.localGet(baseLocal),
    ...E.localGet(idxLocal),
    ...E.i32Const(1),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load16U(0),
    ...E.end(),
  ]
}

/**
 * Loads one code unit like {@link emitLoadUnit} and folds ASCII `A-Z` to
 * `a-z`, storing the result in `outLocal`. Stack-neutral.
 */
function emitLoadFolded(
  outLocal: number,
  baseLocal: number,
  encLocal: number,
  idxLocal: number,
): number[] {
  return [
    ...emitLoadUnit(baseLocal, encLocal, idxLocal),
    ...E.localTee(outLocal),
    ...E.i32Const(0x41),
    ...E.i32GeU(),
    ...E.localGet(outLocal),
    ...E.i32Const(0x5b),
    ...E.i32LtU(),
    ...E.i32And(),
    ...E.if_(I32),
    ...E.localGet(outLocal),
    ...E.i32Const(32),
    ...E.i32Add(),
    ...E.else_(),
    ...E.localGet(outLocal),
    ...E.end(),
    ...E.localSet(outLocal),
  ]
}

/**
 * Copies `lenLocal` units from `baseLocal`/`encLocal` into `dstLocal`/
 * `outEncLocal` starting at output unit index `diLocal`, using `iLocal` as
 * the source cursor and `cLocal` as scratch. `encLocal`/`outEncLocal` hold
 * flags words; Latin-1 is selected by `WSTR_FLAG_LATIN1`.
 */
function emitCopyRun(
  baseLocal: number,
  lenLocal: number,
  encLocal: number,
  outEncLocal: number,
  dstLocal: number,
  diLocal: number,
  iLocal: number,
  cLocal: number,
): number[] {
  return [
    ...E.i32Const(0),
    ...E.localSet(iLocal),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(iLocal),
    ...E.localGet(lenLocal),
    ...E.i32GeU(),
    ...E.br_if(1),
    ...emitLoadUnit(baseLocal, encLocal, iLocal),
    ...E.localSet(cLocal),
    ...E.localGet(outEncLocal),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.if_(),
    // Latin-1 output: u8 at dst + di + 16.
    ...E.localGet(dstLocal),
    ...E.localGet(diLocal),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.localGet(cLocal),
    ...E.i32Store8(0),
    ...E.else_(),
    // UTF-16LE output: u16 at dst + di * 2 + 16.
    ...E.localGet(dstLocal),
    ...E.localGet(diLocal),
    ...E.i32Const(1),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.localGet(cLocal),
    ...E.i32Store16(0),
    ...E.end(),
    ...E.localGet(diLocal),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(diLocal),
    ...E.localGet(iLocal),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(iLocal),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
  ]
}

interface FuncDef {
  params: number[]
  results: number[]
  locals: number[]
  body: Body
}

function emitStrFlatten(core: RuntimeCoreRefs): FuncDef {
  // params: ptr=0. locals: 1=len, 2=flags, 3=isLatin, 4=flatTmp, 5=dst,
  // 6=destPos, 7=stackBase, 8=sp, 9=cap, 10=cur, 11=curFlags, 12=left,
  // 13=right, 14=leafLen, 15=leafFlags, 16=i, 17=c, 18=newBase, 19=newCap, 20=k.
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Load(0), ...E.localSet(1)])
  push(body, [...E.localGet(0), ...E.i32Load(4), ...E.localSet(2)])
  // if ((flags & CONS) == 0) return ptr
  push(body, [
    ...E.localGet(2),
    ...E.i32Const(WSTR_FLAG_CONS),
    ...E.i32And(),
    ...E.i32Eqz(),
    ...E.if_(),
    ...E.localGet(0),
    ...E.return_(),
    ...E.end(),
  ])
  // if (flatPtr != 0) return flatPtr
  push(body, [
    ...E.localGet(0),
    ...E.i32Load(24),
    ...E.localTee(4),
    ...E.if_(),
    ...E.localGet(4),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(2),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.localSet(3),
  ])
  // dst = alloc(16 + (isLatin ? len : len*2))
  push(body, [
    ...E.localGet(3),
    ...E.if_(I32),
    ...E.localGet(1),
    ...E.else_(),
    ...E.localGet(1),
    ...E.i32Const(1),
    ...E.i32Shl(),
    ...E.end(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.call(core.alloc),
    ...E.localSet(5),
  ])
  push(body, [...E.localGet(5), ...E.localGet(1), ...E.i32Store(0)])
  push(body, [...E.localGet(5), ...E.localGet(3), ...E.i32Store(4)])
  push(body, [...E.localGet(5), ...E.f64Const(0), ...E.f64Store(8)])
  // stack: cap=64, base=alloc(256), sp=0, push root
  push(body, [...E.i32Const(64), ...E.localSet(9)])
  push(body, [...E.localGet(9), ...E.i32Const(2), ...E.i32Shl(), ...E.call(core.alloc), ...E.localSet(7)])
  push(body, [...E.i32Const(0), ...E.localSet(8)])
  push(body, [...E.localGet(7), ...E.localGet(0), ...E.i32Store(0)])
  push(body, [...E.i32Const(1), ...E.localSet(8)])
  push(body, [...E.i32Const(0), ...E.localSet(6)])
  // grow helper fragment (doubles cap, copies): uses 18=newBase,19=newCap,20=k
  const emitGrow = (): number[] => [
    ...E.localGet(9),
    ...E.i32Const(1),
    ...E.i32Shl(),
    ...E.localSet(19),
    ...E.localGet(19),
    ...E.i32Const(2),
    ...E.i32Shl(),
    ...E.call(core.alloc),
    ...E.localSet(18),
    ...E.i32Const(0),
    ...E.localSet(20),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(20),
    ...E.localGet(9),
    ...E.i32GeU(),
    ...E.br_if(1),
    ...E.localGet(18),
    ...E.localGet(20),
    ...E.i32Const(2),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localGet(7),
    ...E.localGet(20),
    ...E.i32Const(2),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i32Load(0),
    ...E.i32Store(0),
    ...E.localGet(20),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(20),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
    ...E.localGet(18),
    ...E.localSet(7),
    ...E.localGet(19),
    ...E.localSet(9),
  ]
  // outer DFS loop (single stack, iterative — never recurses)
  push(body, [...E.block(), ...E.loop()])
  // if sp==0 -> done
  push(body, [...E.localGet(8), ...E.i32Eqz(), ...E.br_if(1)])
  // pop cur
  push(body, [
    ...E.localGet(8),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.localTee(8),
    ...E.i32Const(2),
    ...E.i32Shl(),
    ...E.localGet(7),
    ...E.i32Add(),
    ...E.i32Load(0),
    ...E.localSet(10),
  ])
  push(body, [...E.localGet(10), ...E.i32Load(4), ...E.localSet(11)])
  // if leaf -> copy, else cons handling
  push(body, [
    ...E.localGet(11),
    ...E.i32Const(WSTR_FLAG_CONS),
    ...E.i32And(),
    ...E.i32Eqz(),
    ...E.if_(),
    // ---- leaf: copy leafLen units into dst ----
    ...E.localGet(10),
    ...E.i32Load(0),
    ...E.localSet(14),
    ...E.localGet(11),
    ...E.localSet(15),
    ...E.i32Const(0),
    ...E.localSet(16),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(16),
    ...E.localGet(14),
    ...E.i32GeU(),
    ...E.br_if(1),
    // c = load unit from leaf
    ...E.localGet(15),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.if_(I32),
    ...E.localGet(10),
    ...E.localGet(16),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load8U(0),
    ...E.else_(),
    ...E.localGet(10),
    ...E.localGet(16),
    ...E.i32Const(1),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load16U(0),
    ...E.end(),
    ...E.localSet(17),
    // store to dst
    ...E.localGet(3),
    ...E.if_(),
    ...E.localGet(5),
    ...E.localGet(6),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.localGet(17),
    ...E.i32Store8(0),
    ...E.else_(),
    ...E.localGet(5),
    ...E.localGet(6),
    ...E.i32Const(1),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.localGet(17),
    ...E.i32Store16(0),
    ...E.end(),
    ...E.localGet(16),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(16),
    ...E.localGet(6),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(6),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
    ...E.else_(),
    // ---- cons: flatPtr? ----
    ...E.localGet(10),
    ...E.i32Load(24),
    ...E.localSet(4),
    ...E.localGet(4),
    ...E.if_(),
    // push flatPtr (needs 1 slot)
    ...E.localGet(8),
    ...E.localGet(9),
    ...E.i32Eq(),
    ...E.if_(),
    ...emitGrow(),
    ...E.end(),
    ...E.localGet(7),
    ...E.localGet(8),
    ...E.i32Const(2),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localGet(4),
    ...E.i32Store(0),
    ...E.localGet(8),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(8),
    ...E.else_(),
    // no flat: push right + left (needs 2 slots)
    ...E.localGet(10),
    ...E.i32Load(16),
    ...E.localSet(12),
    ...E.localGet(10),
    ...E.i32Load(20),
    ...E.localSet(13),
    ...E.localGet(8),
    ...E.i32Const(2),
    ...E.i32Add(),
    ...E.localGet(9),
    ...E.i32GtU(),
    ...E.if_(),
    ...emitGrow(),
    ...E.end(),
    ...E.localGet(7),
    ...E.localGet(8),
    ...E.i32Const(2),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localGet(13),
    ...E.i32Store(0),
    ...E.localGet(8),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(8),
    ...E.localGet(7),
    ...E.localGet(8),
    ...E.i32Const(2),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localGet(12),
    ...E.i32Store(0),
    ...E.localGet(8),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(8),
    ...E.end(),
    ...E.end(),
  ])
  push(body, [...E.br(0)])
  push(body, [...E.end(), ...E.end()])
  // publish flatPtr + return dst
  push(body, [...E.localGet(0), ...E.localGet(5), ...E.i32Store(24)])
  push(body, [...E.localGet(5)])
  return {
    params: [I32],
    results: [I32],
    locals: [
      I32, I32, I32, I32, I32, I32, I32, I32, I32, I32,
      I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32,
    ],
    body,
  }
}

function emitStrConcat(core: RuntimeCoreRefs, flattenIdx: number): FuncDef {
  // params: a=0, b=1. locals: sa=2, sb=3, pa=4, pb=5, lena=6, lenb=7,
  // flagsa=8, flagsb=9, outLatin=10, outLen=11, dst=12, di=13, i=14, c=15.
  const body: Body = []
  push(body, [...E.localGet(0), ...E.call(core.valToString), ...E.localSet(2)])
  push(body, [...E.localGet(1), ...E.call(core.valToString), ...E.localSet(3)])
  push(body, [
    ...E.localGet(2),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.localGet(3),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(3),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.localGet(2),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(2), ...E.i32WrapI64(), ...E.localTee(4), ...E.i32Load(0), ...E.localSet(6)])
  push(body, [...E.localGet(4), ...E.i32Load(4), ...E.localSet(8)])
  push(body, [...E.localGet(3), ...E.i32WrapI64(), ...E.localTee(5), ...E.i32Load(0), ...E.localSet(7)])
  push(body, [...E.localGet(5), ...E.i32Load(4), ...E.localSet(9)])
  // outLatin = (flagsa & LATIN1) & (flagsb & LATIN1): Latin-1 only if both are.
  push(body, [
    ...E.localGet(8),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.localGet(9),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.i32And(),
    ...E.localSet(10),
  ])
  push(body, [...E.localGet(6), ...E.localGet(7), ...E.i32Add(), ...E.localSet(11)])
  // Cons fast path: lenA + lenB >= 16 -> O(1) rope node.
  push(body, [
    ...E.localGet(11),
    ...E.i32Const(16),
    ...E.i32GeU(),
    ...E.if_(),
    ...E.i32Const(32),
    ...E.call(core.alloc),
    ...E.localTee(12),
    ...E.localGet(11),
    ...E.i32Store(0),
    ...E.localGet(12),
    ...E.localGet(10),
    ...E.i32Const(WSTR_FLAG_CONS),
    ...E.i32Or(),
    ...E.i32Store(4),
    ...E.localGet(12),
    ...E.f64Const(0),
    ...E.f64Store(8),
    ...E.localGet(12),
    ...E.localGet(4),
    ...E.i32Store(16),
    ...E.localGet(12),
    ...E.localGet(5),
    ...E.i32Store(20),
    ...E.localGet(12),
    ...E.i32Const(0),
    ...E.i32Store(24),
    ...E.localGet(12),
    ...E.i32Const(0),
    ...E.i32Store(28),
    ...emitBoxStr(12),
    ...E.return_(),
    ...E.end(),
  ])
  // Small-string flat path (< 16): flatten operands if they are Cons.
  push(body, [...E.localGet(4), ...E.call(flattenIdx), ...E.localSet(4)])
  push(body, [...E.localGet(5), ...E.call(flattenIdx), ...E.localSet(5)])
  push(body, [...E.localGet(4), ...E.i32Load(4), ...E.localSet(8)])
  push(body, [...E.localGet(5), ...E.i32Load(4), ...E.localSet(9)])
  push(body, [
    ...E.localGet(8),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.localGet(9),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.i32And(),
    ...E.localSet(10),
  ])
  push(body, [
    ...E.localGet(11),
    ...E.localGet(10),
    ...E.if_(I32),
    ...E.i32Const(1),
    ...E.else_(),
    ...E.i32Const(2),
    ...E.end(),
    ...E.i32Mul(),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.call(core.alloc),
    ...E.localSet(12),
  ])
  push(body, [...E.localGet(12), ...E.localGet(11), ...E.i32Store(0)])
  push(body, [...E.localGet(12), ...E.localGet(10), ...E.i32Store(4)])
  push(body, [...E.localGet(12), ...E.f64Const(0), ...E.f64Store(8)])
  push(body, [...E.i32Const(0), ...E.localSet(13)])
  push(body, emitCopyRun(4, 6, 8, 10, 12, 13, 14, 15))
  push(body, emitCopyRun(5, 7, 9, 10, 12, 13, 14, 15))
  push(body, emitBoxStr(12))
  return {
    params: [I64, I64],
    results: [I64],
    locals: [I64, I64, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32],
    body,
  }
}

function emitStrLength(core: RuntimeCoreRefs): FuncDef {
  // param: v=0. local: s=1.
  const body: Body = []
  push(body, [
    ...E.localGet(0),
    ...E.call(core.valToString),
    ...E.localTee(1),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(F64),
    ...E.f64Const(0),
    ...E.else_(),
    ...E.localGet(1),
    ...E.i32WrapI64(),
    ...E.i32Load(0),
    ...E.f64ConvertI32U(),
    ...E.end(),
  ])
  return { params: [I64], results: [F64], locals: [I64], body }
}

function emitStrLetterOf(core: RuntimeCoreRefs, opts: RuntimeOpsOptions, flattenIdx: number): FuncDef {
  // params: idx=0, str=1. locals: n=2 (f64), s=3 (i64),
  // ptr=4, len=5, flags=6, code=7.
  const body: Body = []
  push(body, [...E.localGet(0), ...E.call(core.valToNumber), ...E.localSet(2)])
  push(body, [
    ...E.localGet(1),
    ...E.call(core.valToString),
    ...E.localTee(3),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(3), ...E.i32WrapI64(), ...E.localSet(4)])
  // Fast path: skip $strFlatten when already flat ((flags & CONS) == 0).
  // Cons ropes with a cached flatPtr also skip the call (general-purpose).
  push(body, [
    ...E.localGet(4),
    ...E.i32Load(4),
    ...E.localSet(6),
    ...E.localGet(6),
    ...E.i32Const(WSTR_FLAG_CONS),
    ...E.i32And(),
    ...E.if_(),
    ...E.localGet(4),
    ...E.i32Load(24),
    ...E.localTee(7),
    ...E.if_(),
    ...E.localGet(7),
    ...E.localSet(4),
    ...E.else_(),
    ...E.localGet(4),
    ...E.call(flattenIdx),
    ...E.localSet(4),
    ...E.end(),
    ...E.end(),
  ])
  push(body, [...E.localGet(4), ...E.i32Load(0), ...E.localSet(5)])
  push(body, [...E.localGet(4), ...E.i32Load(4), ...E.localSet(6)])
  // NaN index -> empty.
  push(body, [
    ...E.localGet(2),
    ...E.localGet(2),
    ...E.f64Ne(),
    ...E.if_(),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.return_(),
    ...E.end(),
  ])
  // Truncate toward zero (1-based index).
  push(body, [...E.localGet(2), ...E.f64Trunc(), ...E.localSet(2)])
  // Out of range -> empty (also covers -Infinity via the lower bound).
  push(body, [
    ...E.localGet(2),
    ...E.f64Const(1),
    ...E.f64Lt(),
    ...E.if_(),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(2),
    ...E.localGet(5),
    ...E.f64ConvertI32U(),
    ...E.f64Gt(),
    ...E.if_(),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.return_(),
    ...E.end(),
  ])
  // Guard the f64 -> i32 conversion against a trap.
  push(body, [
    ...E.localGet(2),
    ...E.f64Const(2147483647),
    ...E.f64Gt(),
    ...E.if_(),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.return_(),
    ...E.end(),
  ])
  // code = unit[idx - 1]; idx0 = t - 1 is in [0, len - 1] here.
  push(body, [...E.localGet(2), ...E.f64Const(1), ...E.f64Sub(), ...E.i32TruncF64S(), ...E.localSet(7)])
  push(body, [...emitLoadUnit(4, 6, 7), ...E.localSet(7)])
  if (opts.asciiTableBase !== undefined) {
    const base = opts.asciiTableBase
    if (!Number.isInteger(base) || base < 0 || base > 0xffffffff) {
      throw new RangeError(`asciiTableBase must be a u32 byte address: ${base}`)
    }
    push(body, [
      ...E.localGet(7),
      ...E.i32Const(128),
      ...E.i32LtU(),
      ...E.if_(),
      ...E.i32Const(base),
      ...E.localGet(7),
      ...E.i32Const(3),
      ...E.i32Shl(),
      ...E.i32Add(),
      ...E.i64Load(0),
      ...E.return_(),
      ...E.end(),
    ])
  }
  // Allocate a 1-char WStr preserving the source encoding (Latin-1 bit only,
  // uncached, numCache 0.0).
  push(body, [
    ...E.localGet(6),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.if_(I32),
    ...E.i32Const(WSTR_HEADER_SIZE + 1),
    ...E.else_(),
    ...E.i32Const(WSTR_HEADER_SIZE + 2),
    ...E.end(),
    ...E.call(core.alloc),
    ...E.localSet(4),
  ])
  push(body, [...E.localGet(4), ...E.i32Const(1), ...E.i32Store(0)])
  push(body, [...E.localGet(4), ...E.localGet(6), ...E.i32Const(WSTR_FLAG_LATIN1), ...E.i32And(), ...E.i32Store(4)])
  push(body, [...E.localGet(4), ...E.f64Const(0), ...E.f64Store(8)])
  push(body, [
    ...E.localGet(6),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.if_(),
    ...E.localGet(4),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.localGet(7),
    ...E.i32Store8(0),
    ...E.else_(),
    ...E.localGet(4),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.localGet(7),
    ...E.i32Store16(0),
    ...E.end(),
  ])
  push(body, emitBoxStr(4))
  return {
    params: [I64, I64],
    results: [I64],
    locals: [F64, I64, I32, I32, I32, I32],
    body,
  }
}

function emitStrContains(core: RuntimeCoreRefs, flattenIdx: number): FuncDef {
  // params: hay=0, needle=1. locals: sh=2, sn=3,
  // ph=4, pn=5, hl=6, nl=7, he=8, ne=9, i=10, j=11, ch=12, cn=13, match=14, k=15.
  const body: Body = []
  // Fast paths before $valToString to avoid $formatF64 host calls on floats:
  // empty needle ("" or undefined, which stringifies to "") is always
  // contained -> 1 without formatting either side.
  push(body, [
    ...E.localGet(1),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.localGet(1),
    ...E.i64Const(VAL_UNDEFINED),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
  ])
  // Empty haystack with definitely-non-empty needle -> 0 without formatting
  // the needle float. Heap-empty needle (len 0) still counts as empty -> 1.
  push(body, [
    ...E.localGet(0),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.localGet(0),
    ...E.i64Const(VAL_UNDEFINED),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    // needle == TRUE/FALSE -> non-empty -> 0
    ...E.localGet(1),
    ...E.i64Const(VAL_TRUE),
    ...E.i64Eq(),
    ...E.localGet(1),
    ...E.i64Const(VAL_FALSE),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
    // needle == NAN -> "NaN" non-empty -> 0
    ...E.localGet(1),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
    // number (non-tag-space) -> stringifies non-empty -> 0
    ...E.localGet(1),
    ...E.i64Const(48n),
    ...E.i64ShrU(),
    ...E.i32WrapI64(),
    ...E.i32Const(0xfff8),
    ...E.i32And(),
    ...E.i32Const(TOP_TAG_SPACE),
    ...E.i32Ne(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
    // heap string: len 0 -> empty needle -> 1, else -> 0
    ...E.localGet(1),
    ...E.i64Const(48n),
    ...E.i64ShrU(),
    ...E.i32WrapI64(),
    ...E.i32Const(0x7ff9),
    ...E.i32Eq(),
    ...E.if_(),
    ...E.localGet(1),
    ...E.i32WrapI64(),
    ...E.i32Load(0),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.else_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
  ])
  push(body, [...E.localGet(0), ...E.call(core.valToString), ...E.localSet(2)])
  push(body, [...E.localGet(1), ...E.call(core.valToString), ...E.localSet(3)])
  // Empty needle -> 1. (Empty haystack with non-empty needle -> 0.)
  push(body, [
    ...E.localGet(3),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(2),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(2), ...E.i32WrapI64(), ...E.localSet(4)])
  push(body, [...E.localGet(4), ...E.call(flattenIdx), ...E.localTee(4), ...E.i32Load(0), ...E.localSet(6)])
  push(body, [...E.localGet(4), ...E.i32Load(4), ...E.localSet(8)])
  push(body, [...E.localGet(3), ...E.i32WrapI64(), ...E.localSet(5)])
  push(body, [...E.localGet(5), ...E.call(flattenIdx), ...E.localTee(5), ...E.i32Load(0), ...E.localSet(7)])
  push(body, [...E.localGet(5), ...E.i32Load(4), ...E.localSet(9)])
  // Needle longer than haystack -> 0.
  push(body, [
    ...E.localGet(7),
    ...E.localGet(6),
    ...E.i32GtU(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
  ])
  // Latin-1 fast path (general-purpose, not benchmark-specific): when both
  // flattened strings are Latin-1, scan bytes directly with a first-character
  // pre-filter, folding ASCII A-Z. Mirrors the approach in
  // `../xyo-cpp/src/core/string_util.cpp` (`findCaseInsensitive`).
  // Optimized: `hayData`/`needleData` are hoisted; `needleLen == 1` uses a
  // dedicated tight scan; for longer needles the outer scan compares the raw
  // byte (`| 0x20` when `firstChar` is `a-z`) before the folded inner loop,
  // and the inner loop reuses a hoisted `hayData + i` base.
  {
    const HAYDATA = 16
    const NEEDLEDATA = 17
    const FIRST = 18
    const LIMIT = 19
    const BASE = 15
    // Fold helper: expects the raw byte on the stack, folds ASCII A-Z via
    // `localTee(cLocal)` + range test, leaves the folded value on the stack
    // and also stored in `cLocal`.
    const foldByte = (cLocal: number): number[] => [
      ...E.localTee(cLocal),
      ...E.i32Const(0x41),
      ...E.i32GeU(),
      ...E.localGet(cLocal),
      ...E.i32Const(0x5b),
      ...E.i32LtU(),
      ...E.i32And(),
      ...E.if_(I32),
      ...E.localGet(cLocal),
      ...E.i32Const(32),
      ...E.i32Add(),
      ...E.else_(),
      ...E.localGet(cLocal),
      ...E.end(),
    ]
    // Tight `needleLen == 1` scan. `useOr` selects the `(c | 0x20) == first`
    // variant (valid when `first` is `a-z`) vs exact equality.
    const emitNeedleLen1 = (useOr: boolean): number[] => [
      ...E.i32Const(0),
      ...E.localSet(10),
      ...E.block(),
      ...E.loop(),
      ...E.localGet(10),
      ...E.localGet(6),
      ...E.i32GeU(),
      ...E.br_if(1),
      ...E.localGet(HAYDATA),
      ...E.localGet(10),
      ...E.i32Add(),
      ...E.i32Load8U(0),
      ...(useOr ? [...E.i32Const(0x20), ...E.i32Or()] : []),
      ...E.localGet(FIRST),
      ...E.i32Eq(),
      ...E.if_(),
      ...E.i32Const(1),
      ...E.return_(),
      ...E.end(),
      ...E.localGet(10),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.localSet(10),
      ...E.br(0),
      ...E.end(),
      ...E.end(),
    ]
    // Outer scan for `needleLen > 1`. `useOr` selects the pre-filter.
    const emitOuter = (useOr: boolean): number[] => [
      ...E.localGet(6),
      ...E.localGet(7),
      ...E.i32Sub(),
      ...E.localSet(LIMIT),
      ...E.i32Const(0),
      ...E.localSet(10),
      ...E.block(),
      ...E.loop(),
      ...E.localGet(10),
      ...E.localGet(LIMIT),
      ...E.i32GtU(),
      ...E.br_if(1),
      // Prefilter on the first byte before the folded inner loop.
      ...E.localGet(HAYDATA),
      ...E.localGet(10),
      ...E.i32Add(),
      ...E.i32Load8U(0),
      ...(useOr ? [...E.i32Const(0x20), ...E.i32Or()] : []),
      ...E.localGet(FIRST),
      ...E.i32Ne(),
      ...E.if_(),
      ...E.localGet(10),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.localSet(10),
      ...E.br(1),
      ...E.end(),
      // Hoisted base = hayData + i; inner compares j = 1..nl-1 folded.
      ...E.localGet(HAYDATA),
      ...E.localGet(10),
      ...E.i32Add(),
      ...E.localSet(BASE),
      ...E.i32Const(1),
      ...E.localSet(11),
      ...E.block(),
      ...E.loop(),
      ...E.localGet(11),
      ...E.localGet(7),
      ...E.i32GeU(),
      ...E.br_if(1),
      ...E.localGet(BASE),
      ...E.localGet(11),
      ...E.i32Add(),
      ...E.i32Load8U(0),
      ...foldByte(12),
      ...E.localSet(12),
      ...E.localGet(NEEDLEDATA),
      ...E.localGet(11),
      ...E.i32Add(),
      ...E.i32Load8U(0),
      ...foldByte(13),
      ...E.localSet(13),
      ...E.localGet(12),
      ...E.localGet(13),
      ...E.i32Ne(),
      ...E.if_(),
      ...E.br(2),
      ...E.end(),
      ...E.localGet(11),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.localSet(11),
      ...E.br(0),
      ...E.end(),
      ...E.end(),
      ...E.localGet(11),
      ...E.localGet(7),
      ...E.i32GeU(),
      ...E.if_(),
      ...E.i32Const(1),
      ...E.return_(),
      ...E.end(),
      ...E.localGet(10),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.localSet(10),
      ...E.br(0),
      ...E.end(),
      ...E.end(),
    ]
    // `firstIsLower = FIRST in 'a'..'z'`.
    const emitFirstIsLower = (): number[] => [
      ...E.localGet(FIRST),
      ...E.i32Const(97),
      ...E.i32GeU(),
      ...E.localGet(FIRST),
      ...E.i32Const(122),
      ...E.i32LeU(),
      ...E.i32And(),
    ]
    push(body, [
      ...E.localGet(8),
      ...E.i32Const(WSTR_FLAG_LATIN1),
      ...E.i32And(),
      ...E.localGet(9),
      ...E.i32Const(WSTR_FLAG_LATIN1),
      ...E.i32And(),
      ...E.i32And(),
      ...E.if_(),
      // hayData = ph + 16; needleData = pn + 16 (hoisted).
      ...E.localGet(4),
      ...E.i32Const(WSTR_HEADER_SIZE),
      ...E.i32Add(),
      ...E.localSet(HAYDATA),
      ...E.localGet(5),
      ...E.i32Const(WSTR_HEADER_SIZE),
      ...E.i32Add(),
      ...E.localSet(NEEDLEDATA),
      // firstChar = fold(needleData[0]).
      ...E.localGet(NEEDLEDATA),
      ...E.i32Load8U(0),
      ...foldByte(FIRST),
      ...E.localSet(FIRST),
      // Dedicated needleLen == 1 tight scan.
      ...E.localGet(7),
      ...E.i32Const(1),
      ...E.i32Eq(),
      ...E.if_(),
      ...emitFirstIsLower(),
      ...E.if_(),
      ...emitNeedleLen1(true),
      ...E.else_(),
      ...emitNeedleLen1(false),
      ...E.end(),
      ...E.else_(),
      ...emitFirstIsLower(),
      ...E.if_(),
      ...emitOuter(true),
      ...E.else_(),
      ...emitOuter(false),
      ...E.end(),
      ...E.end(),
      ...E.i32Const(0),
      ...E.return_(),
      ...E.end(),
    ])
  }
  push(body, [...E.i32Const(0), ...E.localSet(10)])
  push(body, [
    ...E.block(),
    ...E.loop(),
    // i > hl - nl -> done (hl >= nl here, so no wraparound).
    ...E.localGet(10),
    ...E.localGet(6),
    ...E.localGet(7),
    ...E.i32Sub(),
    ...E.i32GtU(),
    ...E.br_if(1),
    ...E.i32Const(1),
    ...E.localSet(14),
    ...E.i32Const(0),
    ...E.localSet(11),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(11),
    ...E.localGet(7),
    ...E.i32GeU(),
    ...E.br_if(1),
    ...E.localGet(10),
    ...E.localGet(11),
    ...E.i32Add(),
    ...E.localSet(15),
    ...emitLoadFolded(12, 4, 8, 15),
    ...emitLoadFolded(13, 5, 9, 11),
    ...E.localGet(12),
    ...E.localGet(13),
    ...E.i32Ne(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.localSet(14),
    // NOTE: the enclosing `if` is itself a branch label, so exiting the
    // inner loop from here is depth 2, not 1.
    ...E.br(2),
    ...E.end(),
    ...E.localGet(11),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(11),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
    ...E.localGet(14),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
    ...E.localGet(10),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(10),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
  ])
  push(body, [...E.i32Const(0)])
  return {
    params: [I64, I64],
    results: [I32],
    locals: [I64, I64, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32],
    body,
  }
}

function emitValCompare(core: RuntimeCoreRefs, flattenIdx: number): FuncDef {
  // params: a=0, b=1.
  // locals: sa=2, sb=3 (i64); fa=4, fb=5 (f64); pa=6, pb=7, la=8, lb=9,
  // flaga=10, flagb=11, i=12, ca=13, cb=14, min=15, aNum=16, bNum=17 (i32).
  const isHeapString = (param: number): number[] => [
    ...E.localGet(param),
    ...E.i64Const(48n),
    ...E.i64ShrU(),
    ...E.i32WrapI64(),
    ...E.i32Const(0x7ff9),
    ...E.i32Eq(),
  ]
  const isNumberValue = (param: number): number[] => [
    // ((v >> 48) & 0xfff8) != 0x7ff8
    ...E.localGet(param),
    ...E.i64Const(48n),
    ...E.i64ShrU(),
    ...E.i32WrapI64(),
    ...E.i32Const(0xfff8),
    ...E.i32And(),
    ...E.i32Const(TOP_TAG_SPACE),
    ...E.i32Ne(),
    // || v == VAL_NAN
    ...E.localGet(param),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.i32Or(),
  ]
  const loadNumCache = (pLocal: number, fLocal: number, flagsLocal: number): number[] => [
    // if ((flags & NUM_CACHED) == 0) f = parse(ptr) else f = f64.load(ptr+8)
    ...E.localGet(flagsLocal),
    ...E.i32Const(WSTR_FLAG_NUM_CACHED),
    ...E.i32And(),
    ...E.i32Eqz(),
    ...E.if_(),
    ...E.localGet(pLocal),
    ...E.call(core.parseStrToNum),
    ...E.localSet(fLocal),
    ...E.else_(),
    ...E.localGet(pLocal),
    ...E.f64Load(8),
    ...E.localSet(fLocal),
    ...E.end(),
    // reload flags (parse updates them) and test numState == NUM (1)
    ...E.localGet(pLocal),
    ...E.i32Load(4),
    ...E.localSet(flagsLocal),
    ...E.localGet(flagsLocal),
    ...E.i32Const(WSTR_NUM_STATE_MASK),
    ...E.i32And(),
    ...E.i32Const(WSTR_NUM_STATE_SHIFT),
    ...E.i32ShrU(),
    ...E.i32Const(WSTR_NUM_STATE_NUM),
    ...E.i32Eq(),
  ]
  const classify = (
    param: number,
    fLocal: number,
    numLocal: number,
    pLocal: number,
    lenLocal: number,
    flagsLocal: number,
  ): number[] => [
    // VAL_FALSE -> 0
    ...E.localGet(param),
    ...E.i64Const(VAL_FALSE),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.f64Const(0),
    ...E.localSet(fLocal),
    ...E.i32Const(1),
    ...E.localSet(numLocal),
    ...E.else_(),
    // VAL_TRUE -> 1
    ...E.localGet(param),
    ...E.i64Const(VAL_TRUE),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.f64Const(1),
    ...E.localSet(fLocal),
    ...E.i32Const(1),
    ...E.localSet(numLocal),
    ...E.else_(),
    // VAL_EMPTY_STR -> non-numeric
    ...E.localGet(param),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.localSet(numLocal),
    ...E.else_(),
    // VAL_UNDEFINED -> non-numeric
    ...E.localGet(param),
    ...E.i64Const(VAL_UNDEFINED),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.localSet(numLocal),
    ...E.else_(),
    // heap string?
    ...isHeapString(param),
    ...E.if_(),
    ...E.localGet(param),
    ...E.i32WrapI64(),
    ...E.call(flattenIdx),
    ...E.localTee(pLocal),
    ...E.i32Load(0),
    ...E.localSet(lenLocal),
    ...E.localGet(pLocal),
    ...E.i32Load(4),
    ...E.localSet(flagsLocal),
    ...loadNumCache(pLocal, fLocal, flagsLocal),
    ...E.localSet(numLocal),
    ...E.else_(),
    // number?
    ...isNumberValue(param),
    ...E.if_(),
    ...E.localGet(param),
    ...E.f64ReinterpretI64(),
    ...E.localTee(fLocal),
    ...E.localGet(fLocal),
    ...E.f64Ne(),
    ...E.i32Eqz(),
    ...E.localSet(numLocal),
    ...E.else_(),
    // color / unknown tags -> non-numeric (lexical)
    ...E.i32Const(0),
    ...E.localSet(numLocal),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
  ]

  const loadHeader = (
    sLocal: number,
    pLocal: number,
    lenLocal: number,
    flagsLocal: number,
  ): number[] => [
    ...E.localGet(sLocal),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.localSet(lenLocal),
    ...E.i32Const(0),
    ...E.localSet(flagsLocal),
    ...E.i32Const(0),
    ...E.localSet(pLocal),
    ...E.else_(),
    ...E.localGet(sLocal),
    ...E.i32WrapI64(),
    ...E.call(flattenIdx),
    ...E.localTee(pLocal),
    ...E.i32Load(0),
    ...E.localSet(lenLocal),
    ...E.localGet(pLocal),
    ...E.i32Load(4),
    ...E.localSet(flagsLocal),
    ...E.end(),
  ]

  const body: Body = []
  push(body, classify(0, 4, 16, 6, 8, 10))
  push(body, classify(1, 5, 17, 7, 9, 11))
  push(body, [
    ...E.localGet(16),
    ...E.localGet(17),
    ...E.i32And(),
    ...E.if_(I32),
    // Both numeric: equal (covers -0 == +0 and equal infinities) -> 0.
    ...E.localGet(4),
    ...E.localGet(5),
    ...E.f64Eq(),
    ...E.if_(I32),
    ...E.i32Const(0),
    ...E.else_(),
    ...E.localGet(4),
    ...E.localGet(5),
    ...E.f64Lt(),
    ...E.if_(I32),
    ...E.i32Const(-1),
    ...E.else_(),
    ...E.i32Const(1),
    ...E.end(),
    ...E.end(),
    ...E.else_(),
    // Fast path: empty-string (or undefined, which stringifies to "") vs
    // definitely-non-empty stringified value. Avoids $valToString (and the
    // $formatF64 host call for floats) when the result is determined by
    // emptiness alone: "" < any non-empty string, and "" == "".
    // if (a == EMPTY || a == UNDEF) {
    //   if (b == EMPTY || b == UNDEF) return 0;
    //   if (bNum) return -1;
    //   if (b == NAN) return -1;
    //   if (isHeapString(b)) return len(b) ? -1 : 0;
    // }
    ...E.localGet(0),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.localGet(0),
    ...E.i64Const(VAL_UNDEFINED),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.localGet(1),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.localGet(1),
    ...E.i64Const(VAL_UNDEFINED),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
    ...E.localGet(17),
    ...E.if_(),
    ...E.i32Const(-1),
    ...E.return_(),
    ...E.end(),
    ...E.localGet(1),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(-1),
    ...E.return_(),
    ...E.end(),
    ...isHeapString(1),
    ...E.if_(),
    ...E.localGet(1),
    ...E.i32WrapI64(),
    ...E.i32Load(0),
    ...E.if_(),
    ...E.i32Const(-1),
    ...E.return_(),
    ...E.else_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    // Symmetric: if (b == EMPTY || b == UNDEF) {
    //   if (aNum) return 1;
    //   if (a == NAN) return 1;
    //   if (isHeapString(a)) return len(a) ? 1 : 0;
    //   (both-empty already returned above)
    // }
    ...E.localGet(1),
    ...E.i64Const(VAL_EMPTY_STR),
    ...E.i64Eq(),
    ...E.localGet(1),
    ...E.i64Const(VAL_UNDEFINED),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.localGet(16),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
    ...E.localGet(0),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
    ...isHeapString(0),
    ...E.if_(),
    ...E.localGet(0),
    ...E.i32WrapI64(),
    ...E.i32Load(0),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.else_(),
    ...E.i32Const(0),
    ...E.return_(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    // Fast path: finite f64 number vs heap/bool/NAN string starting with an
    // ASCII letter. Finite floats stringify to '-' or a digit (both < 'a'),
    // so they are always smaller than a letter-leading string. Avoids
    // $valToString / $formatF64 host calls for cases like `distest < "infinity"`.
    // a finite float vs b letter-string -> -1.
    ...isNumberValue(0),
    ...E.if_(),
    ...E.localGet(4),
    ...E.f64Abs(),
    ...E.f64Const(Infinity),
    ...E.f64Lt(),
    ...E.if_(),
    // b == TRUE/FALSE/NAN -> "true"/"false"/"NaN" start with a letter -> -1.
    ...E.localGet(1),
    ...E.i64Const(VAL_TRUE),
    ...E.i64Eq(),
    ...E.localGet(1),
    ...E.i64Const(VAL_FALSE),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.localGet(1),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.i32Const(-1),
    ...E.return_(),
    ...E.end(),
    ...isHeapString(1),
    ...E.if_(),
    ...E.localGet(7),
    ...E.i32Load(0),
    ...E.if_(),
    // len > 0: load first unit of b, fold A-Z, test a-z.
    ...E.localGet(11),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.if_(I32),
    ...E.localGet(7),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load8U(0),
    ...E.else_(),
    ...E.localGet(7),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load16U(0),
    ...E.end(),
    ...E.localSet(13),
    ...E.localGet(13),
    ...E.i32Const(0x41),
    ...E.i32GeU(),
    ...E.localGet(13),
    ...E.i32Const(0x5b),
    ...E.i32LtU(),
    ...E.i32And(),
    ...E.if_(),
    ...E.localGet(13),
    ...E.i32Const(32),
    ...E.i32Add(),
    ...E.localSet(13),
    ...E.end(),
    ...E.localGet(13),
    ...E.i32Const(97),
    ...E.i32GeU(),
    ...E.localGet(13),
    ...E.i32Const(122),
    ...E.i32LeU(),
    ...E.i32And(),
    ...E.if_(),
    ...E.i32Const(-1),
    ...E.return_(),
    ...E.end(),
    ...E.else_(),
    // b heap-empty -> a non-empty > b empty -> 1.
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    // Symmetric: b finite float vs a letter-string -> 1.
    ...isNumberValue(1),
    ...E.if_(),
    ...E.localGet(5),
    ...E.f64Abs(),
    ...E.f64Const(Infinity),
    ...E.f64Lt(),
    ...E.if_(),
    ...E.localGet(0),
    ...E.i64Const(VAL_TRUE),
    ...E.i64Eq(),
    ...E.localGet(0),
    ...E.i64Const(VAL_FALSE),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.localGet(0),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
    ...isHeapString(0),
    ...E.if_(),
    ...E.localGet(6),
    ...E.i32Load(0),
    ...E.if_(),
    ...E.localGet(10),
    ...E.i32Const(WSTR_FLAG_LATIN1),
    ...E.i32And(),
    ...E.if_(I32),
    ...E.localGet(6),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load8U(0),
    ...E.else_(),
    ...E.localGet(6),
    ...E.i32Const(WSTR_HEADER_SIZE),
    ...E.i32Add(),
    ...E.i32Load16U(0),
    ...E.end(),
    ...E.localSet(13),
    ...E.localGet(13),
    ...E.i32Const(0x41),
    ...E.i32GeU(),
    ...E.localGet(13),
    ...E.i32Const(0x5b),
    ...E.i32LtU(),
    ...E.i32And(),
    ...E.if_(),
    ...E.localGet(13),
    ...E.i32Const(32),
    ...E.i32Add(),
    ...E.localSet(13),
    ...E.end(),
    ...E.localGet(13),
    ...E.i32Const(97),
    ...E.i32GeU(),
    ...E.localGet(13),
    ...E.i32Const(122),
    ...E.i32LeU(),
    ...E.i32And(),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.return_(),
    ...E.end(),
    ...E.else_(),
    // a heap-empty -> a empty < b non-empty -> -1.
    ...E.i32Const(-1),
    ...E.return_(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    // String path: case-insensitive lexicographic comparison.
    ...E.localGet(0),
    ...E.call(core.valToString),
    ...E.localSet(2),
    ...E.localGet(1),
    ...E.call(core.valToString),
    ...E.localSet(3),
    ...loadHeader(2, 6, 8, 10),
    ...loadHeader(3, 7, 9, 11),
    // min = la < lb ? la : lb.
    ...E.localGet(8),
    ...E.localGet(9),
    ...E.localGet(8),
    ...E.localGet(9),
    ...E.i32LtU(),
    ...E.select(),
    ...E.localSet(15),
    ...E.i32Const(0),
    ...E.localSet(12),
    ...E.block(I32),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(12),
    ...E.localGet(15),
    ...E.i32GeU(),
    ...E.br_if(1),
    ...emitLoadFolded(13, 6, 10, 12),
    ...emitLoadFolded(14, 7, 11, 12),
    ...E.localGet(13),
    ...E.localGet(14),
    ...E.i32Ne(),
    ...E.if_(),
    ...E.localGet(13),
    ...E.localGet(14),
    ...E.i32LtU(),
    ...E.if_(I32),
    ...E.i32Const(-1),
    ...E.else_(),
    ...E.i32Const(1),
    ...E.end(),
    // NOTE: the enclosing `if` is itself a branch label, so reaching the
    // result block from here is depth 3, not 2.
    ...E.br(3),
    ...E.end(),
    ...E.localGet(12),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(12),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
    // All shared units equal: shorter string is smaller.
    ...E.localGet(8),
    ...E.localGet(9),
    ...E.i32Eq(),
    ...E.if_(I32),
    ...E.i32Const(0),
    ...E.else_(),
    ...E.localGet(8),
    ...E.localGet(9),
    ...E.i32LtU(),
    ...E.if_(I32),
    ...E.i32Const(-1),
    ...E.else_(),
    ...E.i32Const(1),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
  ])
  return {
    params: [I64, I64],
    results: [I32],
    locals: [I64, I64, F64, F64, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32],
    body,
  }
}

function emitScratchMod(): FuncDef {
  // params: a=0, b=1 (f64). a - floor(a / b) * b, NaN when b == 0 or
  // either operand is NaN.
  const nan = (inner: number[]): number[] => [...E.if_(F64), ...E.f64Const(Number.NaN), ...E.else_(), ...inner, ...E.end()]
  const body: Body = [
    ...E.localGet(1),
    ...E.f64Const(0),
    ...E.f64Eq(),
    ...nan([
      ...E.localGet(0),
      ...E.localGet(0),
      ...E.f64Ne(),
      ...nan([
        ...E.localGet(1),
        ...E.localGet(1),
        ...E.f64Ne(),
        ...nan([
          ...E.localGet(0),
          ...E.localGet(0),
          ...E.localGet(1),
          ...E.f64Div(),
          ...E.f64Floor(),
          ...E.localGet(1),
          ...E.f64Mul(),
          ...E.f64Sub(),
        ]),
      ]),
    ]),
  ]
  return { params: [F64, F64], results: [F64], locals: [], body }
}

function emitScratchRound(): FuncDef {
  // param: x=0 (f64). locals: t=1, frac=2 (f64). JS Math.round semantics:
  // half rounds up, Math.round(-0.5) is -0, |x| >= 2^52 passes through.
  const body: Body = []
  push(body, [
    // NaN -> NaN.
    ...E.localGet(0),
    ...E.localGet(0),
    ...E.f64Ne(),
    ...E.if_(F64),
    ...E.localGet(0),
    ...E.else_(),
    // |x| >= 2^52 -> x (also covers infinities).
    ...E.localGet(0),
    ...E.f64Const(4503599627370496),
    ...E.f64Ge(),
    ...E.if_(F64),
    ...E.localGet(0),
    ...E.else_(),
    ...E.localGet(0),
    ...E.f64Const(-4503599627370496),
    ...E.f64Le(),
    ...E.if_(F64),
    ...E.localGet(0),
    ...E.else_(),
    ...E.localGet(0),
    ...E.f64Trunc(),
    ...E.localSet(1),
    ...E.localGet(0),
    ...E.localGet(1),
    ...E.f64Sub(),
    ...E.localSet(2),
    ...E.localGet(0),
    ...E.f64Const(0),
    ...E.f64Gt(),
    ...E.if_(F64),
    ...E.localGet(2),
    ...E.f64Const(0.5),
    ...E.f64Ge(),
    ...E.if_(F64),
    ...E.localGet(1),
    ...E.f64Const(1),
    ...E.f64Add(),
    ...E.else_(),
    ...E.localGet(1),
    ...E.end(),
    ...E.else_(),
    // x <= 0 (includes -0, which falls through to trunc == -0).
    ...E.localGet(2),
    ...E.f64Const(-0.5),
    ...E.f64Lt(),
    ...E.if_(F64),
    ...E.localGet(1),
    ...E.f64Const(1),
    ...E.f64Sub(),
    ...E.else_(),
    ...E.localGet(1),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
  ])
  return { params: [F64], results: [F64], locals: [F64, F64], body }
}

/**
 * Emits all eight runtime operations into `builder`, wiring them to the core
 * helpers in `core`. Returns the function index of each emitted function.
 * Every emitted function is exported under its `$`-prefixed name.
 */
export function emitRuntimeOps(
  builder: WasmModuleBuilder,
  core: RuntimeCoreRefs,
  opts: RuntimeOpsOptions = {},
): RuntimeOpsRefs {
  void WSTR_FLAG_CONS
  const flattenDef = emitStrFlatten(core)
  const flattenIdx = builder.addFunction('$strFlatten', flattenDef.params, flattenDef.results, flattenDef.locals, flattenDef.body)
  const defs = {
    strConcat: emitStrConcat(core, flattenIdx),
    strLength: emitStrLength(core),
    strLetterOf: emitStrLetterOf(core, opts, flattenIdx),
    strContains: emitStrContains(core, flattenIdx),
    valCompare: emitValCompare(core, flattenIdx),
    scratchMod: emitScratchMod(),
    scratchRound: emitScratchRound(),
  } as const
  const names = {
    strConcat: '$strConcat',
    strLength: '$strLength',
    strLetterOf: '$strLetterOf',
    strContains: '$strContains',
    valCompare: '$valCompare',
    scratchMod: '$scratchMod',
    scratchRound: '$scratchRound',
  } as const
  const refs = { strFlatten: flattenIdx } as Record<keyof typeof defs | 'strFlatten', number>
  for (const key of Object.keys(defs) as (keyof typeof defs)[]) {
    const def = defs[key]
    refs[key] = builder.addFunction(names[key], def.params, def.results, def.locals, def.body)
  }
  return refs as RuntimeOpsRefs
}
