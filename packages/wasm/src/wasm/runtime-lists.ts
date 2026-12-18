import { ValType, WasmModuleBuilder } from './encoder'
import * as E from './encoder'
import {
  VAL_EMPTY_STR,
  VAL_NAN,
  VAL_UNDEFINED,
  WSTR_FLAG_CONS,
  WSTR_FLAG_NUM_CACHED,
  WSTR_NUM_NAN as WSTR_NUM_STATE_NAN,
  WSTR_NUM_NUMBER as WSTR_NUM_STATE_NUM,
  WSTR_NUM_WHITESPACE_ZERO as WSTR_NUM_STATE_WS_ZERO,
} from './value-abi'

/**
 * Pure-WASM dynamic list runtime (`WList`) for Scratch lists storing
 * 64-bit NaN-boxed `i64` values in WASM linear memory.
 *
 * ```text
 * WList header in WASM linear memory (16 bytes, 8-byte aligned):
 *   +0  i32  dataPtr (pointer to `i64[cap]` array in WASM heap, 0 if cap == 0)
 *   +4  i32  len     (current length, `0 <= len <= cap`)
 *   +8  i32  cap     (allocated capacity in elements)
 *   +12 i32  reserved (0)
 * ```
 *
 * Emitted code only uses WASM linear memory, locals, and two core helper
 * functions supplied by the host module:
 *
 * - `$alloc(sizeBytes: i32) -> i32` — bump-allocates `sizeBytes` and returns
 *   the byte pointer.
 * - `$valToNumber(v: i64) -> f64` — accepted for signature uniformity with
 *   `emitRuntimeOps`; the current list functions take `f64` indices
 *   directly and do not call it.
 */

export const WLIST_HEADER_BYTES = 16
export const WLIST_OFF_DATA = 0
export const WLIST_OFF_LEN = 4
export const WLIST_OFF_CAP = 8
export const WLIST_OFF_RESERVED = 12

export interface RuntimeListsCoreRefs {
  alloc: number
  valToNumber: number
  /** Optional `$valCompare(a: i64, b: i64) -> i32` for Scratch equality. */
  valCompare?: number
  /** Optional `$parseStrToNum(ptr: i32) -> f64` to pre-cache the needle. */
  parseStrToNum?: number
}

export interface RuntimeListsRefs {
  listClear: number
  listLength: number
  listAdd: number
  listItemNum: number
  listReplaceNum: number
  listDeleteNum: number
  listInsertNum: number
  listIndexOf: number
  listContains: number
}

const I32 = ValType.i32
const I64 = ValType.i64
const F64 = ValType.f64

void VAL_EMPTY_STR

type Body = number[]

function push(body: Body, ...frags: number[][]): void {
  for (const frag of frags) {
    for (let i = 0; i < frag.length; i++) body.push(frag[i]!)
  }
}

function emitEmptyReturn(): number[] {
  return [...E.i64Const(VAL_EMPTY_STR), ...E.return_()]
}

/** `newCapLocal = capLocal == 0 ? 16 : capLocal * 2`. Stack-neutral. */
function emitNewCap(capLocal: number, newCapLocal: number): number[] {
  return [
    ...E.localGet(capLocal),
    ...E.i32Eqz(),
    ...E.if_(I32),
    ...E.i32Const(16),
    ...E.else_(),
    ...E.localGet(capLocal),
    ...E.i32Const(1),
    ...E.i32Shl(),
    ...E.end(),
    ...E.localSet(newCapLocal),
  ]
}

/**
 * Copy `lenLocal` `i64` elements from `dataLocal` to `newPtrLocal` using
 * `kLocal` as the loop cursor. Stack-neutral.
 */
function emitCopyI64(dataLocal: number, newPtrLocal: number, lenLocal: number, kLocal: number): number[] {
  return [
    ...E.i32Const(0),
    ...E.localSet(kLocal),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(kLocal),
    ...E.localGet(lenLocal),
    ...E.i32GeU(),
    ...E.br_if(1),
    // dest = newPtr + (k << 3)
    ...E.localGet(newPtrLocal),
    ...E.localGet(kLocal),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    // value = i64.load(data + (k << 3))
    ...E.localGet(dataLocal),
    ...E.localGet(kLocal),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i64Load(0),
    ...E.i64Store(0),
    ...E.localGet(kLocal),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(kLocal),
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

function emitListClear(): FuncDef {
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Const(0), ...E.i32Store(WLIST_OFF_LEN)])
  return { params: [I32], results: [], locals: [], body }
}

function emitListLength(): FuncDef {
  const body: Body = [...E.localGet(0), ...E.i32Load(WLIST_OFF_LEN), ...E.f64ConvertI32U()]
  return { params: [I32], results: [F64], locals: [], body }
}

function emitListAdd(core: RuntimeListsCoreRefs): FuncDef {
  // params: hdr=0, val=1(i64). locals: len=2, cap=3, data=4, newCap=5, newPtr=6, k=7.
  const LEN = 2
  const CAP = 3
  const DATA = 4
  const NEWCAP = 5
  const NEWPTR = 6
  const K = 7
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_LEN), ...E.localSet(LEN)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_CAP), ...E.localSet(CAP)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_DATA), ...E.localSet(DATA)])
  push(body, [
    ...E.localGet(LEN),
    ...E.localGet(CAP),
    ...E.i32Eq(),
    ...E.if_(),
    ...emitNewCap(CAP, NEWCAP),
    ...E.localGet(NEWCAP),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.call(core.alloc),
    ...E.localSet(NEWPTR),
    ...emitCopyI64(DATA, NEWPTR, LEN, K),
    ...E.localGet(0),
    ...E.localGet(NEWPTR),
    ...E.i32Store(WLIST_OFF_DATA),
    ...E.localGet(0),
    ...E.localGet(NEWCAP),
    ...E.i32Store(WLIST_OFF_CAP),
    ...E.localGet(NEWPTR),
    ...E.localSet(DATA),
    ...E.end(),
  ])
  // data[len] = val
  push(body, [
    ...E.localGet(DATA),
    ...E.localGet(LEN),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localGet(1),
    ...E.i64Store(0),
  ])
  // len += 1
  push(body, [
    ...E.localGet(0),
    ...E.localGet(LEN),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.i32Store(WLIST_OFF_LEN),
  ])
  return { params: [I32, I64], results: [], locals: [I32, I32, I32, I32, I32, I32], body }
}

function emitListItemNum(): FuncDef {
  // params: hdr=0, idx=1(f64) -> i64. locals: len=2(i32), data=3(i32), f=4(f64), i=5(i32).
  const LEN = 2
  const DATA = 3
  const F = 4
  const I = 5
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_LEN), ...E.localSet(LEN)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_DATA), ...E.localSet(DATA)])
  // NaN -> empty
  push(body, [
    ...E.localGet(1),
    ...E.localGet(1),
    ...E.f64Ne(),
    ...E.if_(),
    ...emitEmptyReturn(),
    ...E.end(),
  ])
  push(body, [...E.localGet(1), ...E.f64Floor(), ...E.localSet(F)])
  // f < 1 -> empty
  push(body, [
    ...E.localGet(F),
    ...E.f64Const(1),
    ...E.f64Lt(),
    ...E.if_(),
    ...emitEmptyReturn(),
    ...E.end(),
  ])
  // f > len -> empty (f64 compare avoids any i32 conversion trap)
  push(body, [
    ...E.localGet(F),
    ...E.localGet(LEN),
    ...E.f64ConvertI32U(),
    ...E.f64Gt(),
    ...E.if_(),
    ...emitEmptyReturn(),
    ...E.end(),
  ])
  push(body, [...E.localGet(F), ...E.i32TruncF64S(), ...E.localSet(I)])
  // Redundant i32 bounds check for safety.
  push(body, [
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32LtS(),
    ...E.if_(),
    ...emitEmptyReturn(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(I),
    ...E.localGet(LEN),
    ...E.i32GtS(),
    ...E.if_(),
    ...emitEmptyReturn(),
    ...E.end(),
  ])
  // data[(i - 1)]
  push(body, [
    ...E.localGet(DATA),
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i64Load(0),
  ])
  return { params: [I32, F64], results: [I64], locals: [I32, I32, F64, I32], body }
}

function emitListReplaceNum(): FuncDef {
  // params: hdr=0, idx=1(f64), val=2(i64). locals: len=3, data=4, f=5(f64), i=6.
  const LEN = 3
  const DATA = 4
  const F = 5
  const I = 6
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_LEN), ...E.localSet(LEN)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_DATA), ...E.localSet(DATA)])
  push(body, [
    ...E.localGet(1),
    ...E.localGet(1),
    ...E.f64Ne(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(1), ...E.f64Floor(), ...E.localSet(F)])
  push(body, [
    ...E.localGet(F),
    ...E.f64Const(1),
    ...E.f64Lt(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(F),
    ...E.localGet(LEN),
    ...E.f64ConvertI32U(),
    ...E.f64Gt(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(F), ...E.i32TruncF64S(), ...E.localSet(I)])
  push(body, [
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32LtS(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(I),
    ...E.localGet(LEN),
    ...E.i32GtS(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(DATA),
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localGet(2),
    ...E.i64Store(0),
  ])
  return { params: [I32, F64, I64], results: [], locals: [I32, I32, F64, I32], body }
}

function emitListDeleteNum(): FuncDef {
  // params: hdr=0, idx=1(f64). locals: len=2, data=3, f=4(f64), i=5, dst=6, src=7, end=8.
  const LEN = 2
  const DATA = 3
  const F = 4
  const I = 5
  const DST = 6
  const SRC = 7
  const END = 8
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_LEN), ...E.localSet(LEN)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_DATA), ...E.localSet(DATA)])
  push(body, [
    ...E.localGet(1),
    ...E.localGet(1),
    ...E.f64Ne(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(1), ...E.f64Floor(), ...E.localSet(F)])
  push(body, [
    ...E.localGet(F),
    ...E.f64Const(1),
    ...E.f64Lt(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(F),
    ...E.localGet(LEN),
    ...E.f64ConvertI32U(),
    ...E.f64Gt(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(F), ...E.i32TruncF64S(), ...E.localSet(I)])
  push(body, [
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32LtS(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(I),
    ...E.localGet(LEN),
    ...E.i32GtS(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  // Shift [i .. len-1] (0-based) left by 1 using direct pointers.
  // Only when I < LEN; when deleting the last element there is nothing to move.
  push(body, [
    ...E.localGet(I),
    ...E.localGet(LEN),
    ...E.i32LtU(),
    ...E.if_(),
    // dst = data + ((i - 1) << 3)
    ...E.localGet(DATA),
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localSet(DST),
    // src = data + (i << 3)
    ...E.localGet(DATA),
    ...E.localGet(I),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localSet(SRC),
    // end = data + (len << 3)
    ...E.localGet(DATA),
    ...E.localGet(LEN),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localSet(END),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(SRC),
    ...E.localGet(END),
    ...E.i32GeU(),
    ...E.br_if(1),
    ...E.localGet(DST),
    ...E.localGet(SRC),
    ...E.i64Load(0),
    ...E.i64Store(0),
    ...E.localGet(DST),
    ...E.i32Const(8),
    ...E.i32Add(),
    ...E.localSet(DST),
    ...E.localGet(SRC),
    ...E.i32Const(8),
    ...E.i32Add(),
    ...E.localSet(SRC),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(0),
    ...E.localGet(LEN),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.i32Store(WLIST_OFF_LEN),
  ])
  return { params: [I32, F64], results: [], locals: [I32, I32, F64, I32, I32, I32, I32], body }
}

function emitListInsertNum(core: RuntimeListsCoreRefs): FuncDef {
  // params: hdr=0, idx=1(f64), val=2(i64).
  // locals: len=3, cap=4, data=5, newCap=6, newPtr=7, dst=8, src=9, tgt=10, f=11(f64), i=12.
  const LEN = 3
  const CAP = 4
  const DATA = 5
  const NEWCAP = 6
  const NEWPTR = 7
  const DST = 8
  const SRC = 9
  const TGT = 10
  const F = 11
  const I = 12
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_LEN), ...E.localSet(LEN)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_CAP), ...E.localSet(CAP)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_DATA), ...E.localSet(DATA)])
  push(body, [
    ...E.localGet(1),
    ...E.localGet(1),
    ...E.f64Ne(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(1), ...E.f64Floor(), ...E.localSet(F)])
  push(body, [
    ...E.localGet(F),
    ...E.f64Const(1),
    ...E.f64Lt(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  // f > len + 1 -> no-op
  push(body, [
    ...E.localGet(F),
    ...E.localGet(LEN),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.f64ConvertI32U(),
    ...E.f64Gt(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [...E.localGet(F), ...E.i32TruncF64S(), ...E.localSet(I)])
  push(body, [
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32LtS(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  push(body, [
    ...E.localGet(I),
    ...E.localGet(LEN),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.i32GtS(),
    ...E.if_(),
    ...E.return_(),
    ...E.end(),
  ])
  // Ensure capacity for len + 1.
  push(body, [
    ...E.localGet(LEN),
    ...E.localGet(CAP),
    ...E.i32Eq(),
    ...E.if_(),
    ...emitNewCap(CAP, NEWCAP),
    ...E.localGet(NEWCAP),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.call(core.alloc),
    ...E.localSet(NEWPTR),
    ...emitCopyI64(DATA, NEWPTR, LEN, DST),
    ...E.localGet(0),
    ...E.localGet(NEWPTR),
    ...E.i32Store(WLIST_OFF_DATA),
    ...E.localGet(0),
    ...E.localGet(NEWCAP),
    ...E.i32Store(WLIST_OFF_CAP),
    ...E.localGet(NEWPTR),
    ...E.localSet(DATA),
    ...E.end(),
  ])
  // Shift [i-1 .. len-1] (0-based) right by 1, descending, using direct
  // pointers. Skipped when inserting at the end (I > LEN).
  push(body, [
    ...E.localGet(I),
    ...E.localGet(LEN),
    ...E.i32LeU(),
    ...E.if_(),
    // dst = data + (len << 3)
    ...E.localGet(DATA),
    ...E.localGet(LEN),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localSet(DST),
    // src = data + ((len - 1) << 3)
    ...E.localGet(DATA),
    ...E.localGet(LEN),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localSet(SRC),
    // tgt = data + ((i - 1) << 3)
    ...E.localGet(DATA),
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localSet(TGT),
    ...E.block(),
    ...E.loop(),
    ...E.localGet(SRC),
    ...E.localGet(TGT),
    ...E.i32LtU(),
    ...E.br_if(1),
    ...E.localGet(DST),
    ...E.localGet(SRC),
    ...E.i64Load(0),
    ...E.i64Store(0),
    ...E.localGet(DST),
    ...E.i32Const(8),
    ...E.i32Sub(),
    ...E.localSet(DST),
    ...E.localGet(SRC),
    ...E.i32Const(8),
    ...E.i32Sub(),
    ...E.localSet(SRC),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
    ...E.end(),
  ])
  // data[i - 1] = val
  push(body, [
    ...E.localGet(DATA),
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Sub(),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.localGet(2),
    ...E.i64Store(0),
  ])
  // len += 1
  push(body, [
    ...E.localGet(0),
    ...E.localGet(LEN),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.i32Store(WLIST_OFF_LEN),
  ])
  return {
    params: [I32, F64, I64],
    results: [],
    locals: [I32, I32, I32, I32, I32, I32, I32, I32, F64, I32],
    body,
  }
}

function emitListIndexOf(valCompare?: number, parseStrToNum?: number): FuncDef {
  // params: hdr=0, needle=1(i64) -> i32 (1-based index or 0).
  // locals: len=2, data=3, i=4, elem=5(i64), needleIsNum=6, needleF=7(f64),
  //   needleFinite=8, needleNonNum=9, elemF=10(f64), elemIsNum=11, tmp=12,
  //   needlePtr=13, needleLen=14, needleFlags=15.
  //
  // General-purpose fast paths (not benchmark-specific):
  // - `needleFinite` = needle is a number (or numeric string) and not NaN. A
  //   finite/Inf number element that failed the `f64.eq` fast path can never
  //   Scratch-equal the needle (numeric comparison is decisive), so
  //   `valCompare` is skipped unless the element is a tagged non-number
  //   (e.g. heap string "42").
  // - `needleNonNum` = needle is a definitely-non-numeric string (empty,
  //   undefined, zero-length heap string, or heap WStr with cached numState
  //   NAN / WHITESPACE_ZERO). When `parseStrToNum` is available the needle
  //   is pre-cached once before the loop so this is always accurate for heap
  //   strings. A non-NaN number element can never equal it, and a heap string
  //   element with a different length can never equal it (case-insensitive
  //   equality requires equal lengths), so `valCompare` is skipped.
  // - Numeric heap strings (`numState == NUM`) set `needleIsNum` +
  //   `needleF=numCache` so the fast numeric `f64.eq` path applies to number
  //   elements.
  const LEN = 2
  const DATA = 3
  const I = 4
  const ELEM = 5
  const N_IS_NUM = 6
  const N_F = 7
  const N_FINITE = 8
  const N_NONNUM = 9
  const E_F = 10
  const E_IS_NUM = 11
  const TMP = 12
  const N_PTR = 13
  const N_LEN = 14
  const N_FLAGS = 15
  const body: Body = []
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_LEN), ...E.localSet(LEN)])
  push(body, [...E.localGet(0), ...E.i32Load(WLIST_OFF_DATA), ...E.localSet(DATA)])
  // needleIsNum = (((needle >> 48) & 0xfff8) != 0x7ff8) || needle == VAL_NAN
  push(body, [
    ...E.localGet(1),
    ...E.i64Const(48n),
    ...E.i64ShrU(),
    ...E.i32WrapI64(),
    ...E.i32Const(0xfff8),
    ...E.i32And(),
    ...E.i32Const(0x7ff8),
    ...E.i32Ne(),
    ...E.localGet(1),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.localSet(N_IS_NUM),
  ])
  push(body, [...E.localGet(1), ...E.f64ReinterpretI64(), ...E.localSet(N_F)])
  // needleFinite = needleIsNum && (needleF == needleF).
  push(body, [
    ...E.localGet(N_IS_NUM),
    ...E.localGet(N_F),
    ...E.localGet(N_F),
    ...E.f64Eq(),
    ...E.i32And(),
    ...E.localSet(N_FINITE),
  ])
  // needleNonNum / needleLen / numeric-string fast path.
  // Empty/undefined singletons are non-numeric with length 0. Heap strings
  // set N_PTR/N_LEN/N_FLAGS; when `parseStrToNum` is available an uncached
  // needle is parsed ONCE here (it also flattens Cons ropes internally), so
  // `needleNonNum` is always accurate and numeric strings promote to the
  // fast numeric `f64.eq` path. Without `parseStrToNum` we fall back to the
  // cached-only classification (uncached stays unknown).
  push(body, [...E.i32Const(0), ...E.localSet(N_NONNUM)])
  push(body, [...E.i32Const(0), ...E.localSet(N_LEN)])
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
    ...E.localSet(N_NONNUM),
    ...E.else_(),
    ...E.localGet(1),
    ...E.i64Const(48n),
    ...E.i64ShrU(),
    ...E.i32WrapI64(),
    ...E.i32Const(0x7ff9),
    ...E.i32Eq(),
    ...E.if_(),
    ...E.localGet(1),
    ...E.i32WrapI64(),
    ...E.localSet(N_PTR),
    ...E.localGet(N_PTR),
    ...E.i32Load(4),
    ...E.localSet(N_FLAGS),
    // Pre-parse Cons fixup: use the materialized flat node when present.
    ...E.localGet(N_FLAGS),
    ...E.i32Const(WSTR_FLAG_CONS),
    ...E.i32And(),
    ...E.if_(),
    ...E.localGet(N_PTR),
    ...E.i32Load(24),
    ...E.localTee(TMP),
    ...E.if_(),
    ...E.localGet(TMP),
    ...E.localSet(N_PTR),
    ...E.localGet(N_PTR),
    ...E.i32Load(4),
    ...E.localSet(N_FLAGS),
    ...E.end(),
    ...E.end(),
    ...(parseStrToNum !== undefined
      ? [
          // If uncached, parse ONCE to populate numCache/numState.
          ...E.localGet(N_FLAGS),
          ...E.i32Const(WSTR_FLAG_NUM_CACHED),
          ...E.i32And(),
          ...E.i32Eqz(),
          ...E.if_(),
          ...E.localGet(N_PTR),
          ...E.call(parseStrToNum),
          ...E.localSet(N_F),
          // Post-parse Cons fixup: `parseStrToNum` flattens ropes, so the
          // original Cons node now has a flatPtr; follow it.
          ...E.localGet(N_PTR),
          ...E.i32Load(4),
          ...E.i32Const(WSTR_FLAG_CONS),
          ...E.i32And(),
          ...E.if_(),
          ...E.localGet(N_PTR),
          ...E.i32Load(24),
          ...E.localTee(TMP),
          ...E.if_(),
          ...E.localGet(TMP),
          ...E.localSet(N_PTR),
          ...E.end(),
          ...E.end(),
          ...E.localGet(N_PTR),
          ...E.i32Load(4),
          ...E.localSet(N_FLAGS),
          ...E.end(),
        ]
      : []),
    // N_LEN = load(N_PTR).
    ...E.localGet(N_PTR),
    ...E.i32Load(0),
    ...E.localSet(N_LEN),
    ...E.localGet(N_LEN),
    ...E.i32Eqz(),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.localSet(N_NONNUM),
    ...E.else_(),
    ...E.localGet(N_FLAGS),
    ...E.i32Const(WSTR_FLAG_NUM_CACHED),
    ...E.i32And(),
    ...E.if_(),
    ...E.localGet(N_FLAGS),
    ...E.i32Const(0xc),
    ...E.i32And(),
    ...E.i32Const(2),
    ...E.i32ShrU(),
    ...E.localTee(TMP),
    ...E.i32Const(WSTR_NUM_STATE_NUM),
    ...E.i32Eq(),
    ...E.if_(),
    // Numeric string: promote to the numeric fast path.
    ...E.i32Const(1),
    ...E.localSet(N_IS_NUM),
    ...E.localGet(N_PTR),
    ...E.f64Load(8),
    ...E.localSet(N_F),
    ...E.localGet(N_F),
    ...E.localGet(N_F),
    ...E.f64Eq(),
    ...E.localSet(N_FINITE),
    ...E.else_(),
    ...E.localGet(TMP),
    ...E.i32Const(WSTR_NUM_STATE_NAN),
    ...E.i32Eq(),
    ...E.localGet(TMP),
    ...E.i32Const(WSTR_NUM_STATE_WS_ZERO),
    ...E.i32Eq(),
    ...E.i32Or(),
    ...E.if_(),
    ...E.i32Const(1),
    ...E.localSet(N_NONNUM),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
    ...E.end(),
  ])
  push(body, [...E.i32Const(0), ...E.localSet(I)])
  push(body, [
    ...E.block(),
    ...E.loop(),
    ...E.localGet(I),
    ...E.localGet(LEN),
    ...E.i32GeU(),
    ...E.br_if(1),
    // elem = i64.load(data + (i << 3))
    ...E.localGet(DATA),
    ...E.localGet(I),
    ...E.i32Const(3),
    ...E.i32Shl(),
    ...E.i32Add(),
    ...E.i64Load(0),
    ...E.localSet(ELEM),
    // exact bit equality
    ...E.localGet(ELEM),
    ...E.localGet(1),
    ...E.i64Eq(),
    ...E.if_(),
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.return_(),
    ...E.end(),
    // elemF / elemIsNum for the guarded fallback below.
    ...E.localGet(ELEM),
    ...E.f64ReinterpretI64(),
    ...E.localSet(E_F),
    ...E.localGet(ELEM),
    ...E.i64Const(48n),
    ...E.i64ShrU(),
    ...E.i32WrapI64(),
    ...E.i32Const(0xfff8),
    ...E.i32And(),
    ...E.i32Const(0x7ff8),
    ...E.i32Ne(),
    ...E.localGet(ELEM),
    ...E.i64Const(VAL_NAN),
    ...E.i64Eq(),
    ...E.i32Or(),
    ...E.localSet(E_IS_NUM),
    // numeric fast path: needle is a number and elem is a number and f64.eq
    ...E.localGet(N_IS_NUM),
    ...E.localGet(E_IS_NUM),
    ...E.i32And(),
    ...E.if_(),
    ...E.localGet(E_F),
    ...E.localGet(N_F),
    ...E.f64Eq(),
    ...E.if_(),
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.return_(),
    ...E.end(),
    ...E.end(),
  ])
  if (valCompare !== undefined) {
    push(body, [
      // Skip `valCompare` when the outcome is already decided:
      // - finite-number (or numeric-string) needle vs number element
      //   (f64.eq above failed), or
      // - non-numeric-string needle vs non-NaN number element, or
      // - non-numeric-string needle vs heap string with different length.
      ...E.localGet(N_FINITE),
      ...E.localGet(E_IS_NUM),
      ...E.i32And(),
      ...E.if_(),
      ...E.localGet(I),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.localSet(I),
      ...E.br(1),
      ...E.end(),
      ...E.localGet(N_NONNUM),
      ...E.if_(),
      ...E.localGet(E_IS_NUM),
      ...E.localGet(E_F),
      ...E.localGet(E_F),
      ...E.f64Eq(),
      ...E.i32And(),
      ...E.if_(),
      ...E.localGet(I),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.localSet(I),
      ...E.br(2),
      ...E.end(),
      // Length mismatch: heap string elements with len != needleLen can
      // never equal a non-numeric needle (equality requires equal lengths).
      ...E.localGet(ELEM),
      ...E.i64Const(48n),
      ...E.i64ShrU(),
      ...E.i32WrapI64(),
      ...E.i32Const(0x7ff9),
      ...E.i32Eq(),
      ...E.if_(),
      ...E.localGet(ELEM),
      ...E.i32WrapI64(),
      ...E.i32Load(0),
      ...E.localGet(N_LEN),
      ...E.i32Ne(),
      ...E.if_(),
      ...E.localGet(I),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.localSet(I),
      ...E.br(3),
      ...E.end(),
      ...E.end(),
      ...E.end(),
      // Scratch equality fallback (handles case-insensitive strings,
      // numeric strings, etc.): valCompare(elem, needle) == 0.
      ...E.localGet(ELEM),
      ...E.localGet(1),
      ...E.call(valCompare),
      ...E.i32Eqz(),
      ...E.if_(),
      ...E.localGet(I),
      ...E.i32Const(1),
      ...E.i32Add(),
      ...E.return_(),
      ...E.end(),
    ])
  }
  push(body, [
    ...E.localGet(I),
    ...E.i32Const(1),
    ...E.i32Add(),
    ...E.localSet(I),
    ...E.br(0),
    ...E.end(),
    ...E.end(),
  ])
  push(body, [...E.i32Const(0)])
  return {
    params: [I32, I64],
    results: [I32],
    locals: [I32, I32, I32, I64, I32, F64, I32, I32, F64, I32, I32, I32, I32, I32],
    body,
  }
}

function emitListContains(indexOfIdx: number): FuncDef {
  // params: hdr=0, needle=1(i64) -> i32 (1 if found else 0).
  const body: Body = [
    ...E.localGet(0),
    ...E.localGet(1),
    ...E.call(indexOfIdx),
    ...E.i32Const(0),
    ...E.i32Ne(),
  ]
  return { params: [I32, I64], results: [I32], locals: [], body }
}

/**
 * Emits all nine list runtime functions into `builder`, wiring growth
 * allocations to `refs.alloc`. Returns the function index of each emitted
 * function. Every emitted function is exported under its `$`-prefixed name.
 *
 * When `refs.valCompare` is provided (signature `(i64, i64) -> i32`),
 * `$listIndexOf` falls back to it for non-bitwise Scratch equality;
 * otherwise only exact `i64.eq` / numeric `f64.eq` apply.
 */
export function emitRuntimeLists(
  builder: WasmModuleBuilder,
  refs: RuntimeListsCoreRefs,
): RuntimeListsRefs {
  void refs.valToNumber
  const defs = {
    listClear: emitListClear(),
    listLength: emitListLength(),
    listAdd: emitListAdd(refs),
    listItemNum: emitListItemNum(),
    listReplaceNum: emitListReplaceNum(),
    listDeleteNum: emitListDeleteNum(),
    listInsertNum: emitListInsertNum(refs),
    listIndexOf: emitListIndexOf(refs.valCompare, refs.parseStrToNum),
  } as const
  const names = {
    listClear: '$listClear',
    listLength: '$listLength',
    listAdd: '$listAdd',
    listItemNum: '$listItemNum',
    listReplaceNum: '$listReplaceNum',
    listDeleteNum: '$listDeleteNum',
    listInsertNum: '$listInsertNum',
    listIndexOf: '$listIndexOf',
  } as const
  const out = {} as Record<keyof typeof defs, number> & { listContains?: number }
  for (const key of Object.keys(defs) as (keyof typeof defs)[]) {
    const def = defs[key]
    out[key] = builder.addFunction(names[key], def.params, def.results, def.locals, def.body)
  }
  const containsDef = emitListContains(out.listIndexOf)
  out.listContains = builder.addFunction('$listContains', containsDef.params, containsDef.results, containsDef.locals, containsDef.body)
  return out as RuntimeListsRefs
}
