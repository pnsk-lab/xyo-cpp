import { Instr, ValType, WasmModuleBuilder } from './encoder'
import {
  TAG_BASE,
  TAG_COLOR,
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
  WSTR_NUM_NUMBER,
  WSTR_NUM_STATE_MASK,
  WSTR_NUM_STATE_SHIFT,
  WSTR_NUM_NAN,
  WSTR_NUM_UNCACHED,
  WSTR_NUM_WHITESPACE_ZERO,
} from './value-abi'

export function boxString(ptr: number): bigint {
  return TAG_STR | BigInt(ptr >>> 0)
}

export interface RuntimeCore {
  heapPtr: number
  curTargetVarBase: number
  alloc: number
  strFlatten: number
  numCanonical: number
  parseStrToNum: number
  valToNumber: number
  valToBool: number
  intToStr: number
  valToString: number
}

export interface StaticStringPtrs {
  truePtr: number
  falsePtr: number
  nanPtr: number
  infPtr: number
  negInfPtr: number
}

export interface EmitRuntimeCoreOptions {
  initialHeapPtr?: number
  memoryMinPages?: number
  emitMemory?: boolean
  staticStrings?: StaticStringPtrs
  formatF64FuncIdx?: number
  smallIntTableBase?: number
}

function cat(...parts: readonly (number | readonly number[])[]): number[] {
  const out: number[] = []
  for (const p of parts) {
    if (typeof p === 'number') out.push(p)
    else for (let i = 0; i < p.length; i++) out.push(p[i]!)
  }
  return out
}

export function emitRuntimeCore(
  builder: WasmModuleBuilder,
  opts: EmitRuntimeCoreOptions = {},
): RuntimeCore {
  const heapStart = opts.initialHeapPtr ?? 1024
  if (opts.emitMemory !== false) {
    builder.addMemory(opts.memoryMinPages ?? 1, undefined, 'memory')
  }
  const heapPtr = builder.addGlobal(
    ValType.i32,
    true,
    [...Instr.i32Const(heapStart)],
    '$heapPtr',
  )
  const curTargetVarBase = builder.addGlobal(
    ValType.i32,
    true,
    [...Instr.i32Const(0)],
    '$curTargetVarBase',
  )

  // ---- $alloc(bytes: i32) -> i32 ----
  // locals: 1=aligned, 2=old, 3=newEnd, 4=growRes
  const alloc = builder.addFunction(
    '$alloc',
    [ValType.i32],
    [ValType.i32],
    [ValType.i32, ValType.i32, ValType.i32, ValType.i32],
    cat(
      Instr.localGet(0),
      Instr.i32Const(7),
      Instr.i32Add(),
      Instr.i32Const(-8),
      Instr.i32And(),
      Instr.localSet(1),
      Instr.globalGet(heapPtr),
      Instr.localTee(2),
      Instr.localGet(1),
      Instr.i32Add(),
      Instr.localSet(3),
      // if (newEnd > memBytes) grow
      Instr.localGet(3),
      Instr.memorySize(),
      Instr.i32Const(16),
      Instr.i32Shl(),
      Instr.i32GtU(),
      Instr.if(),
      Instr.localGet(3),
      Instr.memorySize(),
      Instr.i32Const(16),
      Instr.i32Shl(),
      Instr.i32Sub(),
      Instr.i32Const(65535),
      Instr.i32Add(),
      Instr.i32Const(16),
      Instr.i32ShrU(),
      Instr.memoryGrow(),
      Instr.localTee(4),
      Instr.i32Const(-1),
      Instr.i32Eq(),
      Instr.if(),
      Instr.unreachable(),
      Instr.end(),
      Instr.end(),
      Instr.localGet(3),
      Instr.globalSet(heapPtr),
      Instr.localGet(2),
    ),
    '$alloc',
  )

  // ---- $strFlatten(ptr: i32) -> i32 ----
  // Iterative Cons flatten with explicit linear-memory stack (no WASM call stack).
  // locals: 1=len 2=flags 3=isLatin 4=flatTmp 5=dst 6=destPos 7=stackBase
  // 8=sp 9=cap 10=cur 11=curFlags 12=left 13=right 14=leafLen 15=leafFlags
  // 16=i 17=c 18=newBase 19=newCap 20=k
  const strFlatten = builder.addFunction(
    '$coreFlatten',
    [ValType.i32],
    [ValType.i32],
    [
      ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32,
      ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32,
      ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32,
      ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32,
    ],    (() => {
      const grow = cat(
        Instr.localGet(9),
        Instr.i32Const(1),
        Instr.i32Shl(),
        Instr.localSet(19),
        Instr.localGet(19),
        Instr.i32Const(2),
        Instr.i32Shl(),
        Instr.call(alloc),
        Instr.localSet(18),
        Instr.i32Const(0),
        Instr.localSet(20),
        Instr.block(),
        Instr.loop(),
        Instr.localGet(20),
        Instr.localGet(9),
        Instr.i32GeU(),
        Instr.br_if(1),
        Instr.localGet(18),
        Instr.localGet(20),
        Instr.i32Const(2),
        Instr.i32Shl(),
        Instr.i32Add(),
        Instr.localGet(7),
        Instr.localGet(20),
        Instr.i32Const(2),
        Instr.i32Shl(),
        Instr.i32Add(),
        Instr.i32Load(0),
        Instr.i32Store(0),
        Instr.localGet(20),
        Instr.i32Const(1),
        Instr.i32Add(),
        Instr.localSet(20),
        Instr.br(0),
        Instr.end(),
        Instr.end(),
        Instr.localGet(18),
        Instr.localSet(7),
        Instr.localGet(19),
        Instr.localSet(9),
      )
      return cat(
        Instr.localGet(0), Instr.i32Load(0), Instr.localSet(1),
        Instr.localGet(0), Instr.i32Load(4), Instr.localSet(2),
        Instr.localGet(2), Instr.i32Const(WSTR_FLAG_CONS), Instr.i32And(),
        Instr.i32Eqz(), Instr.if(),
        Instr.localGet(0), Instr.return(),
        Instr.end(),
        Instr.localGet(0), Instr.i32Load(24), Instr.localTee(4),
        Instr.if(),
        Instr.localGet(4), Instr.return(),
        Instr.end(),
        Instr.localGet(2), Instr.i32Const(1), Instr.i32And(), Instr.localSet(3),
        Instr.localGet(3), Instr.if(ValType.i32),
        Instr.localGet(1),
        Instr.else(),
        Instr.localGet(1), Instr.i32Const(1), Instr.i32Shl(),
        Instr.end(),
        Instr.i32Const(16), Instr.i32Add(), Instr.call(alloc), Instr.localSet(5),
        Instr.localGet(5), Instr.localGet(1), Instr.i32Store(0),
        Instr.localGet(5), Instr.localGet(3), Instr.i32Store(4),
        Instr.localGet(5), Instr.f64Const(0), Instr.f64Store(8),
        Instr.i32Const(64), Instr.localSet(9),
        Instr.localGet(9), Instr.i32Const(2), Instr.i32Shl(),
        Instr.call(alloc), Instr.localSet(7),
        Instr.i32Const(0), Instr.localSet(8),
        Instr.localGet(7), Instr.localGet(0), Instr.i32Store(0),
        Instr.i32Const(1), Instr.localSet(8),
        Instr.i32Const(0), Instr.localSet(6),
        Instr.block(), Instr.loop(),
        Instr.localGet(8), Instr.i32Eqz(), Instr.br_if(1),
        Instr.localGet(8), Instr.i32Const(1), Instr.i32Sub(), Instr.localTee(8),
        Instr.i32Const(2), Instr.i32Shl(), Instr.localGet(7), Instr.i32Add(),
        Instr.i32Load(0), Instr.localSet(10),
        Instr.localGet(10), Instr.i32Load(4), Instr.localSet(11),
        Instr.localGet(11), Instr.i32Const(WSTR_FLAG_CONS), Instr.i32And(),
        Instr.i32Eqz(), Instr.if(),
        // leaf copy
        Instr.localGet(10), Instr.i32Load(0), Instr.localSet(14),
        Instr.localGet(11), Instr.localSet(15),
        Instr.i32Const(0), Instr.localSet(16),
        Instr.block(), Instr.loop(),
        Instr.localGet(16), Instr.localGet(14), Instr.i32GeU(), Instr.br_if(1),
        Instr.localGet(15), Instr.i32Const(1), Instr.i32And(),
        Instr.if(ValType.i32),
        Instr.localGet(10), Instr.localGet(16), Instr.i32Add(),
        Instr.i32Const(16), Instr.i32Add(), Instr.i32Load8U(0),
        Instr.else(),
        Instr.localGet(10), Instr.localGet(16), Instr.i32Const(1), Instr.i32Shl(),
        Instr.i32Add(), Instr.i32Const(16), Instr.i32Add(), Instr.i32Load16U(0),
        Instr.end(), Instr.localSet(17),
        Instr.localGet(3), Instr.if(),
        Instr.localGet(5), Instr.localGet(6), Instr.i32Add(),
        Instr.i32Const(16), Instr.i32Add(), Instr.localGet(17), Instr.i32Store8(0),
        Instr.else(),
        Instr.localGet(5), Instr.localGet(6), Instr.i32Const(1), Instr.i32Shl(),
        Instr.i32Add(), Instr.i32Const(16), Instr.i32Add(),
        Instr.localGet(17), Instr.i32Store16(0),
        Instr.end(),
        Instr.localGet(16), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(16),
        Instr.localGet(6), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(6),
        Instr.br(0),
        Instr.end(), Instr.end(),
        Instr.else(),
        Instr.localGet(10), Instr.i32Load(24), Instr.localSet(4),
        Instr.localGet(4), Instr.if(),
        Instr.localGet(8), Instr.localGet(9), Instr.i32Eq(), Instr.if(),
        ...grow,
        Instr.end(),
        Instr.localGet(7), Instr.localGet(8), Instr.i32Const(2), Instr.i32Shl(),
        Instr.i32Add(), Instr.localGet(4), Instr.i32Store(0),
        Instr.localGet(8), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(8),
        Instr.else(),
        Instr.localGet(10), Instr.i32Load(16), Instr.localSet(12),
        Instr.localGet(10), Instr.i32Load(20), Instr.localSet(13),
        Instr.localGet(8), Instr.i32Const(2), Instr.i32Add(),
        Instr.localGet(9), Instr.i32GtU(), Instr.if(),
        ...grow,
        Instr.end(),
        Instr.localGet(7), Instr.localGet(8), Instr.i32Const(2), Instr.i32Shl(),
        Instr.i32Add(), Instr.localGet(13), Instr.i32Store(0),
        Instr.localGet(8), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(8),
        Instr.localGet(7), Instr.localGet(8), Instr.i32Const(2), Instr.i32Shl(),
        Instr.i32Add(), Instr.localGet(12), Instr.i32Store(0),
        Instr.localGet(8), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(8),
        Instr.end(),
        Instr.end(),
        Instr.br(0),
        Instr.end(), Instr.end(),
        Instr.localGet(0), Instr.localGet(5), Instr.i32Store(24),
        Instr.localGet(5),
      )
    })(),
    '$coreFlatten',
  )

  // ---- $numCanonical(x: f64) -> i64 ----
  const numCanonical = builder.addFunction(
    '$numCanonical',
    [ValType.f64],
    [ValType.i64],
    [],
    cat(
      Instr.localGet(0),
      Instr.localGet(0),
      Instr.f64Ne(),
      Instr.if(ValType.i64),
      Instr.i64Const(VAL_NAN),
      Instr.else(),
      Instr.localGet(0),
      Instr.i64ReinterpretF64(),
      Instr.end(),
    ),
    '$numCanonical',
  )

  // ---- $parseStrToNum(ptr: i32) -> f64 ----
  // WStr: +0 len u32, +4 flags u32, +8 numCache f64, +16 data
  // locals i32 x17 then f64 x4
  // 1=len 2=flags 3=data 4=isLatin 5=start 6=end 7=i 8=c 9=sign
  // 10=addr 11=hasDigits 12=fracCount 13=expSign 14=expVal 15=hasExp 16=tmp 17=digit
  // 18=resF64 19=valF64 20=tmpF 21=powF
  const LEN = 1
  const FLAGS = 2
  const DATA = 3
  const ISLATIN = 4
  const START = 5
  const END = 6
  const I = 7
  const C = 8
  const SIGN = 9
  const ADDR = 10
  const HASDIG = 11
  const FRAC = 12
  const EXPSIGN = 13
  const EXPVAL = 14
  const HASEXP = 15
  const TMP = 16
  const DIGIT = 17
  const RES = 18
  const VAL = 19
  const TMPF = 20
  const POW = 21
  const parseLocals = [
    ValType.i32, ValType.i32, ValType.i32, ValType.i32,
    ValType.i32, ValType.i32, ValType.i32, ValType.i32,
    ValType.i32, ValType.i32, ValType.i32, ValType.i32,
    ValType.i32, ValType.i32, ValType.i32, ValType.i32,
    ValType.i32,
    ValType.f64, ValType.f64, ValType.f64, ValType.f64,
  ]

  // helper: emit char load of string index held in idxLocal into C
  function loadChar(idxLocal: number): number[] {
    return cat(
      Instr.localGet(DATA),
      Instr.localGet(idxLocal),
      Instr.localGet(idxLocal),
      Instr.i32Const(1),
      Instr.i32Shl(),
      Instr.localGet(ISLATIN),
      Instr.select(),
      Instr.i32Add(),
      Instr.localSet(ADDR),
      Instr.localGet(ISLATIN),
      Instr.if(ValType.i32),
      Instr.localGet(ADDR),
      Instr.i32Load8U(),
      Instr.else(),
      Instr.localGet(ADDR),
      Instr.i32Load16U(),
      Instr.end(),
      Instr.localSet(C),
    )
  }
  // isWS(C) -> i32 on stack
  function isWS(): number[] {
    return cat(
      Instr.localGet(C),
      Instr.i32Const(9),
      Instr.i32Eq(),
      Instr.localGet(C),
      Instr.i32Const(10),
      Instr.i32Eq(),
      Instr.i32Or(),
      Instr.localGet(C),
      Instr.i32Const(11),
      Instr.i32Eq(),
      Instr.i32Or(),
      Instr.localGet(C),
      Instr.i32Const(12),
      Instr.i32Eq(),
      Instr.i32Or(),
      Instr.localGet(C),
      Instr.i32Const(13),
      Instr.i32Eq(),
      Instr.i32Or(),
      Instr.localGet(C),
      Instr.i32Const(32),
      Instr.i32Eq(),
      Instr.i32Or(),
    )
  }
  // isDigit(C) -> i32
  function isDigit(): number[] {
    return cat(
      Instr.localGet(C),
      Instr.i32Const(48),
      Instr.i32GeU(),
      Instr.localGet(C),
      Instr.i32Const(57),
      Instr.i32LeU(),
      Instr.i32And(),
    )
  }
  // cache f64 on stack + return, with given state
  function cacheAndReturn(state: number): number[] {
    return cat(
      Instr.localSet(RES),
      Instr.localGet(0),
      Instr.localGet(FLAGS),
      Instr.i32Const(1),
      Instr.i32And(),
      Instr.i32Const(2),
      Instr.i32Or(),
      Instr.i32Const(state),
      Instr.i32Const(2),
      Instr.i32Shl(),
      Instr.i32Or(),
      Instr.i32Store(4),
      Instr.localGet(0),
      Instr.localGet(RES),
      Instr.f64Store(8),
      Instr.localGet(RES),
      Instr.return(),
    )
  }

  // Build parse body incrementally
  const pb: number[][] = []
  // Cons prologue: flatten rope to flat before parsing.
  pb.push(cat(
    Instr.localGet(0), Instr.i32Load(4),
    Instr.i32Const(WSTR_FLAG_CONS), Instr.i32And(),
    Instr.if(),
    Instr.localGet(0), Instr.call(strFlatten), Instr.localSet(0),
    Instr.end(),
  ))
  // prologue
  pb.push(cat(
    Instr.localGet(0), Instr.i32Load(0), Instr.localSet(LEN),
    Instr.localGet(0), Instr.i32Load(4), Instr.localSet(FLAGS),
    Instr.localGet(0), Instr.i32Const(16), Instr.i32Add(), Instr.localSet(DATA),
    Instr.localGet(FLAGS), Instr.i32Const(1), Instr.i32And(), Instr.localSet(ISLATIN),
  ))
  // Fast path: short flat Latin-1 ASCII decimal integers.
  // Flat ((FLAGS & CONS)==0), Latin-1, 1<=LEN<=16, first byte digit or '-'.
  // Tight byte loop with direct loads, f64 accumulate, no whitespace handling.
  // Any non-digit falls through to the slow path. Success caches state 1.
  pb.push(cat(
    Instr.block(),
    Instr.localGet(FLAGS), Instr.i32Const(WSTR_FLAG_CONS), Instr.i32And(), Instr.br_if(0),
    Instr.localGet(FLAGS), Instr.i32Const(1), Instr.i32And(), Instr.i32Eqz(), Instr.br_if(0),
    Instr.localGet(LEN), Instr.i32Eqz(), Instr.br_if(0),
    Instr.localGet(LEN), Instr.i32Const(16), Instr.i32GtU(), Instr.br_if(0),
    Instr.localGet(DATA), Instr.i32Load8U(0), Instr.localSet(C),
    Instr.localGet(C), Instr.i32Const(48), Instr.i32GeU(),
    Instr.localGet(C), Instr.i32Const(57), Instr.i32LeU(), Instr.i32And(),
    Instr.localGet(C), Instr.i32Const(45), Instr.i32Eq(), Instr.i32Or(),
    Instr.i32Eqz(), Instr.br_if(0),
    Instr.localGet(C), Instr.i32Const(45), Instr.i32Eq(), Instr.if(),
    Instr.localGet(LEN), Instr.i32Const(1), Instr.i32Eq(), Instr.br_if(1),
    Instr.i32Const(-1), Instr.localSet(SIGN),
    Instr.i32Const(1), Instr.localSet(I),
    Instr.f64Const(0), Instr.localSet(VAL),
    Instr.else(),
    Instr.localGet(LEN), Instr.i32Const(15), Instr.i32GtU(), Instr.br_if(1),
    Instr.i32Const(1), Instr.localSet(SIGN),
    Instr.i32Const(0), Instr.localSet(I),
    Instr.f64Const(0), Instr.localSet(VAL),
    Instr.end(),
    Instr.block(), Instr.loop(),
    Instr.localGet(I), Instr.localGet(LEN), Instr.i32GeU(), Instr.br_if(1),
    Instr.localGet(DATA), Instr.localGet(I), Instr.i32Add(), Instr.i32Load8U(0), Instr.localSet(C),
    Instr.localGet(C), Instr.i32Const(48), Instr.i32LtU(),
    Instr.localGet(C), Instr.i32Const(57), Instr.i32GtU(), Instr.i32Or(), Instr.br_if(2),
    Instr.localGet(VAL), Instr.f64Const(10), Instr.f64Mul(),
    Instr.localGet(C), Instr.i32Const(48), Instr.i32Sub(), Instr.f64ConvertI32U(), Instr.f64Add(),
    Instr.localSet(VAL),
    Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
    Instr.br(0),
    Instr.end(), Instr.end(),
    Instr.localGet(SIGN), Instr.i32Const(0), Instr.i32LtS(), Instr.if(),
    Instr.localGet(VAL), Instr.f64Neg(), Instr.localSet(VAL),
    Instr.end(),
    Instr.localGet(VAL), ...cacheAndReturn(1),
    Instr.end(),
  ))
  // len==0 -> 0 state3
  pb.push(cat(
    Instr.localGet(LEN), Instr.i32Eqz(), Instr.if(),
    Instr.f64Const(0), ...cacheAndReturn(3),
    Instr.end(),
  ))
  // start=0 end=len
  pb.push(cat(
    Instr.i32Const(0), Instr.localSet(START),
    Instr.localGet(LEN), Instr.localSet(END),
  ))
  // trim leading
  pb.push(cat(
    Instr.block(), Instr.loop(),
    Instr.localGet(START), Instr.localGet(END), Instr.i32GeU(), Instr.br_if(1),
    ...loadChar(START),
    ...isWS(), Instr.i32Eqz(), Instr.br_if(1),
    Instr.localGet(START), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(START),
    Instr.br(0),
    Instr.end(), Instr.end(),
  ))
  // trim trailing
  pb.push(cat(
    Instr.block(), Instr.loop(),
    Instr.localGet(END), Instr.localGet(START), Instr.i32LeU(), Instr.br_if(1),
    Instr.localGet(END), Instr.i32Const(1), Instr.i32Sub(), Instr.localSet(TMP),
    ...loadChar(TMP),
    ...isWS(), Instr.i32Eqz(), Instr.br_if(1),
    Instr.localGet(END), Instr.i32Const(1), Instr.i32Sub(), Instr.localSet(END),
    Instr.br(0),
    Instr.end(), Instr.end(),
  ))
  // empty after trim -> 0 state3
  pb.push(cat(
    Instr.localGet(START), Instr.localGet(END), Instr.i32Eq(), Instr.if(),
    Instr.f64Const(0), ...cacheAndReturn(3),
    Instr.end(),
  ))
  // sign
  pb.push(cat(
    Instr.i32Const(1), Instr.localSet(SIGN),
    ...loadChar(START),
    Instr.localGet(C), Instr.i32Const(43), Instr.i32Eq(), Instr.if(),
    Instr.localGet(START), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(START),
    Instr.else(),
    Instr.localGet(C), Instr.i32Const(45), Instr.i32Eq(), Instr.if(),
    Instr.i32Const(-1), Instr.localSet(SIGN),
    Instr.localGet(START), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(START),
    Instr.end(),
    Instr.end(),
  ))
  // lone sign -> NaN
  pb.push(cat(
    Instr.localGet(START), Instr.localGet(END), Instr.i32Eq(), Instr.if(),
    Instr.f64Const(NaN), ...cacheAndReturn(2),
    Instr.end(),
  ))

  // Infinity: if len==8 and matches
  {
    const matchParts: number[][] = []
    const word = [73, 110, 102, 105, 110, 105, 116, 121]
    for (let k = 0; k < 8; k++) {
      const loadSeq: number[][] = []
      if (k === 0) loadSeq.push(Instr.localGet(START), Instr.localSet(TMP))
      else loadSeq.push(Instr.localGet(START), Instr.i32Const(k), Instr.i32Add(), Instr.localSet(TMP))
      loadSeq.push(loadChar(TMP))
      loadSeq.push(Instr.localGet(C), Instr.i32Const(word[k]!), Instr.i32Eq())
      if (k > 0) loadSeq.push(Instr.i32And())
      matchParts.push(cat(...loadSeq))
    }
    pb.push(cat(
      Instr.localGet(END), Instr.localGet(START), Instr.i32Sub(),
      Instr.i32Const(8), Instr.i32Eq(), Instr.if(),
      ...matchParts,
      Instr.if(),
      // return sign * Inf
      Instr.localGet(SIGN), Instr.i32Const(0), Instr.i32LtS(),
      Instr.if(ValType.f64),
      Instr.f64Const(Infinity), Instr.f64Neg(),
      Instr.else(),
      Instr.f64Const(Infinity),
      Instr.end(),
      ...cacheAndReturn(1),
      Instr.end(),
      Instr.end(),
    ))
  }

  // hex/bin/oct dispatcher
  // hex parse helper
  function hexParse(base: number, kind: 'hex' | 'bin' | 'oct'): number[] {
    // VAL=0, I=START+2, loop
    const loopBody: number[][] = []
    loopBody.push(cat(
      Instr.f64Const(0), Instr.localSet(VAL),
      Instr.localGet(START), Instr.i32Const(2), Instr.i32Add(), Instr.localSet(I),
    ))
    // loop
    const inner: number[] = []
    inner.push(...cat(Instr.block(), Instr.loop()))
    inner.push(...cat(
      Instr.localGet(I), Instr.localGet(END), Instr.i32GeU(), Instr.br_if(1),
    ))
    inner.push(...loadChar(I))
    if (kind === 'hex') {
      inner.push(...cat(
        Instr.i32Const(-1), Instr.localSet(DIGIT),
        Instr.localGet(C), Instr.i32Const(48), Instr.i32GeU(),
        Instr.localGet(C), Instr.i32Const(57), Instr.i32LeU(), Instr.i32And(),
        Instr.if(),
        Instr.localGet(C), Instr.i32Const(48), Instr.i32Sub(), Instr.localSet(DIGIT),
        Instr.end(),
        Instr.localGet(C), Instr.i32Const(97), Instr.i32GeU(),
        Instr.localGet(C), Instr.i32Const(102), Instr.i32LeU(), Instr.i32And(),
        Instr.if(),
        Instr.localGet(C), Instr.i32Const(87), Instr.i32Sub(), Instr.localSet(DIGIT),
        Instr.end(),
        Instr.localGet(C), Instr.i32Const(65), Instr.i32GeU(),
        Instr.localGet(C), Instr.i32Const(70), Instr.i32LeU(), Instr.i32And(),
        Instr.if(),
        Instr.localGet(C), Instr.i32Const(55), Instr.i32Sub(), Instr.localSet(DIGIT),
        Instr.end(),
        Instr.localGet(DIGIT), Instr.i32Const(-1), Instr.i32Eq(), Instr.if(),
        Instr.f64Const(NaN), ...cacheAndReturn(2),
        Instr.end(),
      ))
    } else if (kind === 'bin') {
      inner.push(...cat(
        Instr.localGet(C), Instr.i32Const(48), Instr.i32Eq(),
        Instr.localGet(C), Instr.i32Const(49), Instr.i32Eq(), Instr.i32Or(),
        Instr.i32Eqz(), Instr.if(),
        Instr.f64Const(NaN), ...cacheAndReturn(2),
        Instr.end(),
        Instr.localGet(C), Instr.i32Const(48), Instr.i32Sub(), Instr.localSet(DIGIT),
      ))
    } else {
      inner.push(...cat(
        Instr.localGet(C), Instr.i32Const(48), Instr.i32GeU(),
        Instr.localGet(C), Instr.i32Const(55), Instr.i32LeU(), Instr.i32And(),
        Instr.i32Eqz(), Instr.if(),
        Instr.f64Const(NaN), ...cacheAndReturn(2),
        Instr.end(),
        Instr.localGet(C), Instr.i32Const(48), Instr.i32Sub(), Instr.localSet(DIGIT),
      ))
    }
    // VAL = VAL*base + DIGIT
    inner.push(...cat(
      Instr.localGet(VAL),
      Instr.f64Const(base),
      Instr.f64Mul(),
      Instr.localGet(DIGIT),
      Instr.f64ConvertI32S(),
      Instr.f64Add(),
      Instr.localSet(VAL),
      Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
      Instr.br(0),
    ))
    inner.push(...cat(Instr.end(), Instr.end()))
    // apply sign + return
    inner.push(...cat(
      Instr.localGet(SIGN), Instr.i32Const(0), Instr.i32LtS(), Instr.if(),
      Instr.localGet(VAL), Instr.f64Neg(), Instr.localSet(VAL),
      Instr.end(),
      Instr.localGet(VAL), ...cacheAndReturn(1),
    ))
    return cat(...loopBody, cat(...inner))
  }

  pb.push(cat(
    Instr.localGet(END), Instr.localGet(START), Instr.i32Sub(),
    Instr.i32Const(3), Instr.i32GeU(), Instr.if(),
    ...loadChar(START),
    Instr.localGet(C), Instr.i32Const(48), Instr.i32Eq(), Instr.if(),
    // load START+1
    Instr.localGet(START), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(TMP),
    ...loadChar(TMP),
    // x/X
    Instr.localGet(C), Instr.i32Const(120), Instr.i32Eq(),
    Instr.localGet(C), Instr.i32Const(88), Instr.i32Eq(), Instr.i32Or(),
    Instr.if(),
    ...hexParse(16, 'hex'),
    Instr.end(),
    // b/B
    Instr.localGet(C), Instr.i32Const(98), Instr.i32Eq(),
    Instr.localGet(C), Instr.i32Const(66), Instr.i32Eq(), Instr.i32Or(),
    Instr.if(),
    ...hexParse(2, 'bin'),
    Instr.end(),
    // o/O
    Instr.localGet(C), Instr.i32Const(111), Instr.i32Eq(),
    Instr.localGet(C), Instr.i32Const(79), Instr.i32Eq(), Instr.i32Or(),
    Instr.if(),
    ...hexParse(8, 'oct'),
    Instr.end(),
    Instr.end(),
    Instr.end(),
  ))

  // ---- decimal ----
  {
    const dec: number[] = []
    dec.push(...cat(
      Instr.f64Const(0), Instr.localSet(VAL),
      Instr.i32Const(0), Instr.localSet(HASDIG),
      Instr.i32Const(0), Instr.localSet(FRAC),
      Instr.i32Const(0), Instr.localSet(HASEXP),
      Instr.localGet(START), Instr.localSet(I),
    ))
    // int digits
    dec.push(...cat(
      Instr.block(), Instr.loop(),
      Instr.localGet(I), Instr.localGet(END), Instr.i32GeU(), Instr.br_if(1),
      ...loadChar(I),
      ...isDigit(), Instr.i32Eqz(), Instr.br_if(1),
      Instr.localGet(C), Instr.i32Const(48), Instr.i32Sub(), Instr.localSet(DIGIT),
      Instr.localGet(VAL), Instr.f64Const(10), Instr.f64Mul(),
      Instr.localGet(DIGIT), Instr.f64ConvertI32S(), Instr.f64Add(),
      Instr.localSet(VAL),
      Instr.i32Const(1), Instr.localSet(HASDIG),
      Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
      Instr.br(0),
      Instr.end(), Instr.end(),
    ))
    // optional dot
    dec.push(...cat(
      Instr.localGet(I), Instr.localGet(END), Instr.i32LtU(),
      Instr.if(),
      Instr.localGet(I), Instr.localSet(TMP),
    ))
    // need to load char at I and check '.' without consuming if false.
    // We do: if I<END { load; if c=='.' { I++; frac loop } }
    dec.push(...cat(
      ...loadChar(TMP),
      Instr.localGet(C), Instr.i32Const(46), Instr.i32Eq(), Instr.if(),
      Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
      // frac loop
      Instr.block(), Instr.loop(),
      Instr.localGet(I), Instr.localGet(END), Instr.i32GeU(), Instr.br_if(1),
      ...loadChar(I),
      ...isDigit(), Instr.i32Eqz(), Instr.br_if(1),
      Instr.localGet(C), Instr.i32Const(48), Instr.i32Sub(), Instr.localSet(DIGIT),
      Instr.localGet(VAL), Instr.f64Const(10), Instr.f64Mul(),
      Instr.localGet(DIGIT), Instr.f64ConvertI32S(), Instr.f64Add(),
      Instr.localSet(VAL),
      Instr.i32Const(1), Instr.localSet(HASDIG),
      Instr.localGet(FRAC), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(FRAC),
      Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
      Instr.br(0),
      Instr.end(), Instr.end(),
      Instr.end(),
      Instr.end(),
    ))
    // if !hasDigits -> NaN
    dec.push(...cat(
      Instr.localGet(HASDIG), Instr.i32Eqz(), Instr.if(),
      Instr.f64Const(NaN), ...cacheAndReturn(2),
      Instr.end(),
    ))
    // optional exponent: if I<END and (e|E)
    // We need a flag whether exponent consumed; use block to skip.
    dec.push(...cat(
      Instr.localGet(I), Instr.localGet(END), Instr.i32LtU(), Instr.if(),
      Instr.localGet(I), Instr.localSet(TMP),
      ...loadChar(TMP),
      Instr.localGet(C), Instr.i32Const(101), Instr.i32Eq(),
      Instr.localGet(C), Instr.i32Const(69), Instr.i32Eq(), Instr.i32Or(),
      Instr.if(),
      // consume e
      Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
      Instr.i32Const(1), Instr.localSet(EXPSIGN),
      Instr.i32Const(0), Instr.localSet(EXPVAL),
      Instr.i32Const(0), Instr.localSet(HASEXP),
      // optional sign
      Instr.localGet(I), Instr.localGet(END), Instr.i32LtU(), Instr.if(),
      Instr.localGet(I), Instr.localSet(TMP),
      ...loadChar(TMP),
      Instr.localGet(C), Instr.i32Const(43), Instr.i32Eq(),
      Instr.localGet(C), Instr.i32Const(45), Instr.i32Eq(), Instr.i32Or(),
      Instr.if(),
      Instr.localGet(C), Instr.i32Const(45), Instr.i32Eq(), Instr.if(),
      Instr.i32Const(-1), Instr.localSet(EXPSIGN),
      Instr.else(),
      Instr.i32Const(1), Instr.localSet(EXPSIGN),
      Instr.end(),
      Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
      Instr.end(),
      Instr.end(),
      // exp digits loop
      Instr.block(), Instr.loop(),
      Instr.localGet(I), Instr.localGet(END), Instr.i32GeU(), Instr.br_if(1),
      ...loadChar(I),
      ...isDigit(), Instr.i32Eqz(), Instr.br_if(1),
      Instr.localGet(C), Instr.i32Const(48), Instr.i32Sub(), Instr.localSet(DIGIT),
      Instr.localGet(EXPVAL), Instr.i32Const(10), Instr.i32Mul(),
      Instr.localGet(DIGIT), Instr.i32Add(), Instr.localSet(EXPVAL),
      Instr.i32Const(1), Instr.localSet(HASEXP),
      Instr.localGet(I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(I),
      Instr.br(0),
      Instr.end(), Instr.end(),
      // must have exp digits
      Instr.localGet(HASEXP), Instr.i32Eqz(), Instr.if(),
      Instr.f64Const(NaN), ...cacheAndReturn(2),
      Instr.end(),
      Instr.end(),
      Instr.end(),
    ))
    // trailing garbage?
    dec.push(...cat(
      Instr.localGet(I), Instr.localGet(END), Instr.i32Ne(), Instr.if(),
      Instr.f64Const(NaN), ...cacheAndReturn(2),
      Instr.end(),
    ))
    // apply frac divisor: VAL /= 10^FRAC
    dec.push(...cat(
      Instr.localGet(FRAC), Instr.i32Const(0), Instr.i32GtS(), Instr.if(),
      Instr.f64Const(1), Instr.localSet(POW),
      Instr.i32Const(0), Instr.localSet(TMP),
      Instr.block(), Instr.loop(),
      Instr.localGet(TMP), Instr.localGet(FRAC), Instr.i32GeS(), Instr.br_if(1),
      Instr.localGet(POW), Instr.f64Const(10), Instr.f64Mul(), Instr.localSet(POW),
      Instr.localGet(TMP), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(TMP),
      Instr.br(0),
      Instr.end(), Instr.end(),
      Instr.localGet(VAL), Instr.localGet(POW), Instr.f64Div(), Instr.localSet(VAL),
      Instr.end(),
    ))
    // apply exponent if present
    dec.push(...cat(
      Instr.localGet(HASEXP), Instr.if(),
      // huge exponent fast path
      Instr.localGet(EXPVAL), Instr.i32Const(1000), Instr.i32GtS(), Instr.if(),
      // if VAL==0 -> signed zero else Inf/0
      Instr.localGet(VAL), Instr.f64Const(0), Instr.f64Eq(), Instr.if(),
      Instr.localGet(SIGN), Instr.i32Const(0), Instr.i32LtS(), Instr.if(ValType.f64),
      Instr.f64Const(0), Instr.f64Neg(),
      Instr.else(),
      Instr.f64Const(0),
      Instr.end(),
      ...cacheAndReturn(1),
      Instr.else(),
      Instr.localGet(EXPSIGN), Instr.i32Const(0), Instr.i32GtS(), Instr.if(),
      // positive -> sign*Inf
      Instr.localGet(SIGN), Instr.i32Const(0), Instr.i32LtS(), Instr.if(ValType.f64),
      Instr.f64Const(Infinity), Instr.f64Neg(),
      Instr.else(),
      Instr.f64Const(Infinity),
      Instr.end(),
      ...cacheAndReturn(1),
      Instr.else(),
      // negative huge -> signed zero
      Instr.localGet(SIGN), Instr.i32Const(0), Instr.i32LtS(), Instr.if(ValType.f64),
      Instr.f64Const(0), Instr.f64Neg(),
      Instr.else(),
      Instr.f64Const(0),
      Instr.end(),
      ...cacheAndReturn(1),
      Instr.end(),
      Instr.end(),
      Instr.end(),
      // normal exponent loop
      Instr.i32Const(0), Instr.localSet(TMP),
      Instr.block(), Instr.loop(),
      Instr.localGet(TMP), Instr.localGet(EXPVAL), Instr.i32GeS(), Instr.br_if(1),
      Instr.localGet(EXPSIGN), Instr.i32Const(0), Instr.i32GtS(), Instr.if(),
      Instr.localGet(VAL), Instr.f64Const(10), Instr.f64Mul(), Instr.localSet(VAL),
      Instr.else(),
      Instr.localGet(VAL), Instr.f64Const(10), Instr.f64Div(), Instr.localSet(VAL),
      Instr.end(),
      Instr.localGet(TMP), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(TMP),
      Instr.br(0),
      Instr.end(), Instr.end(),
      Instr.end(),
    ))
    // apply sign
    dec.push(...cat(
      Instr.localGet(SIGN), Instr.i32Const(0), Instr.i32LtS(), Instr.if(),
      Instr.localGet(VAL), Instr.f64Neg(), Instr.localSet(VAL),
      Instr.end(),
      Instr.localGet(VAL), ...cacheAndReturn(1),
    ))
    pb.push(cat(...dec))
  }

  const parseStrToNum = builder.addFunction(
    '$parseStrToNum',
    [ValType.i32],
    [ValType.f64],
    parseLocals,
    cat(...pb),
    '$parseStrToNum',
  )

  // ---- $valToNumber(v: i64) -> f64 ----
  // locals: 1=ptr i32, 2=flags i32, 3=tmpF f64
  const valToNumber = builder.addFunction(
    '$valToNumber',
    [ValType.i64],
    [ValType.f64],
    [ValType.i32, ValType.i32, ValType.f64],
    cat(
      Instr.localGet(0), Instr.i64Const(VAL_TRUE), Instr.i64Eq(), Instr.if(),
      Instr.f64Const(1), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_FALSE), Instr.i64Eq(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_EMPTY_STR), Instr.i64Eq(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_UNDEFINED), Instr.i64Eq(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_NAN), Instr.i64Eq(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      // not boxed -> number
      Instr.localGet(0), Instr.i64Const(TAG_BASE), Instr.i64And(),
      Instr.i64Const(TAG_BASE), Instr.i64Ne(), Instr.if(),
      Instr.localGet(0), Instr.f64ReinterpretI64(), Instr.localSet(3),
      Instr.localGet(3), Instr.localGet(3), Instr.f64Ne(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      Instr.localGet(3), Instr.return(), Instr.end(),
      // boxed: must be string (top16 == 0x7ff9)
      Instr.localGet(0), Instr.i64Const(48n), Instr.i64ShrU(),
      Instr.i64Const(0x7ff9n), Instr.i64Ne(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i32WrapI64(), Instr.localSet(1),
      Instr.localGet(1), Instr.i32Load(4), Instr.localSet(2),
      // cached?
      Instr.localGet(2), Instr.i32Const(2), Instr.i32And(), Instr.if(),
      Instr.localGet(1), Instr.f64Load(8), Instr.localSet(3),
      Instr.localGet(3), Instr.localGet(3), Instr.f64Ne(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      Instr.localGet(3), Instr.return(), Instr.end(),
      // uncached: parse (parse caches itself)
      Instr.localGet(1), Instr.call(parseStrToNum), Instr.localSet(3),
      Instr.localGet(3), Instr.localGet(3), Instr.f64Ne(), Instr.if(),
      Instr.f64Const(0), Instr.return(), Instr.end(),
      Instr.localGet(3), Instr.return(),
    ),
    '$valToNumber',
  )

  // ---- $valToBool(v: i64) -> i32 ----
  // locals: 1=ptr 2=len 3=flags 4=data 5=isLatin 6=addr 7=c, 8=tmpF(f64)
  const VB_PTR = 1
  const VB_LEN = 2
  const VB_FLAGS = 3
  const VB_DATA = 4
  const VB_LATIN = 5
  const VB_ADDR = 6
  const VB_C = 7
  const VB_TMP = 8
  function vbLoadChar(idxLocal: number): number[] {
    return cat(
      Instr.localGet(VB_DATA),
      Instr.localGet(idxLocal),
      Instr.localGet(idxLocal),
      Instr.i32Const(1),
      Instr.i32Shl(),
      Instr.localGet(VB_LATIN),
      Instr.select(),
      Instr.i32Add(),
      Instr.localSet(VB_ADDR),
      Instr.localGet(VB_LATIN),
      Instr.if(ValType.i32),
      Instr.localGet(VB_ADDR),
      Instr.i32Load8U(),
      Instr.else(),
      Instr.localGet(VB_ADDR),
      Instr.i32Load16U(),
      Instr.end(),
      Instr.localSet(VB_C),
    )
  }
  const valToBool = builder.addFunction(
    '$valToBool',
    [ValType.i64],
    [ValType.i32],
    [ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.f64],
    cat(
      Instr.localGet(0), Instr.i64Const(VAL_TRUE), Instr.i64Eq(), Instr.if(),
      Instr.i32Const(1), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_FALSE), Instr.i64Eq(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_EMPTY_STR), Instr.i64Eq(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_UNDEFINED), Instr.i64Eq(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_NAN), Instr.i64Eq(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      // number?
      Instr.localGet(0), Instr.i64Const(TAG_BASE), Instr.i64And(),
      Instr.i64Const(TAG_BASE), Instr.i64Ne(), Instr.if(),
      Instr.localGet(0), Instr.f64ReinterpretI64(), Instr.localSet(9),
      Instr.localGet(9), Instr.localGet(9), Instr.f64Ne(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      Instr.localGet(9), Instr.f64Const(0), Instr.f64Ne(), Instr.return(), Instr.end(),
      // must be string (top16 == 0x7ff9)
      Instr.localGet(0), Instr.i64Const(48n), Instr.i64ShrU(),
      Instr.i64Const(0x7ff9n), Instr.i64Ne(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i32WrapI64(), Instr.localSet(VB_PTR),
      Instr.localGet(VB_PTR), Instr.i32Load(0), Instr.localSet(VB_LEN),
      Instr.localGet(VB_PTR), Instr.i32Load(4), Instr.localSet(VB_FLAGS),
      Instr.localGet(VB_PTR), Instr.i32Const(16), Instr.i32Add(), Instr.localSet(VB_DATA),
      Instr.localGet(VB_FLAGS), Instr.i32Const(1), Instr.i32And(), Instr.localSet(VB_LATIN),
      // Cons rope: O(1) fast paths for len==0 / len>5, else flatten.
      Instr.localGet(VB_FLAGS), Instr.i32Const(WSTR_FLAG_CONS), Instr.i32And(), Instr.if(),
      Instr.localGet(VB_LEN), Instr.i32Eqz(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      Instr.localGet(VB_LEN), Instr.i32Const(5), Instr.i32GtU(), Instr.if(),
      Instr.i32Const(1), Instr.return(), Instr.end(),
      Instr.localGet(VB_PTR), Instr.call(strFlatten), Instr.localSet(VB_PTR),
      Instr.localGet(VB_PTR), Instr.i32Load(0), Instr.localSet(VB_LEN),
      Instr.localGet(VB_PTR), Instr.i32Load(4), Instr.localSet(VB_FLAGS),
      Instr.localGet(VB_PTR), Instr.i32Const(16), Instr.i32Add(), Instr.localSet(VB_DATA),
      Instr.localGet(VB_FLAGS), Instr.i32Const(1), Instr.i32And(), Instr.localSet(VB_LATIN),
      Instr.end(),
      Instr.localGet(VB_LEN), Instr.i32Eqz(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      // len==1 and '0'?
      Instr.localGet(VB_LEN), Instr.i32Const(1), Instr.i32Eq(), Instr.if(),
      Instr.i32Const(0), Instr.localSet(VB_TMP),
      ...vbLoadChar(VB_TMP),
      Instr.localGet(VB_C), Instr.i32Const(48), Instr.i32Eq(), Instr.if(),
      Instr.i32Const(0), Instr.return(), Instr.end(),
      Instr.i32Const(1), Instr.return(),
      Instr.end(),
      // len==5 and "false" case-insensitive?
      Instr.localGet(VB_LEN), Instr.i32Const(5), Instr.i32Eq(), Instr.if(),
      // char 0 f/F
      Instr.i32Const(0), Instr.localSet(VB_TMP),
      ...vbLoadChar(VB_TMP),
      Instr.localGet(VB_C), Instr.i32Const(102), Instr.i32Eq(),
      Instr.localGet(VB_C), Instr.i32Const(70), Instr.i32Eq(), Instr.i32Or(),
      // char 1 a/A
      Instr.i32Const(1), Instr.localSet(VB_TMP),
      ...vbLoadChar(VB_TMP),
      Instr.localGet(VB_C), Instr.i32Const(97), Instr.i32Eq(),
      Instr.localGet(VB_C), Instr.i32Const(65), Instr.i32Eq(), Instr.i32Or(),
      Instr.i32And(),
      // char 2 l/L
      Instr.i32Const(2), Instr.localSet(VB_TMP),
      ...vbLoadChar(VB_TMP),
      Instr.localGet(VB_C), Instr.i32Const(108), Instr.i32Eq(),
      Instr.localGet(VB_C), Instr.i32Const(76), Instr.i32Eq(), Instr.i32Or(),
      Instr.i32And(),
      // char 3 s/S
      Instr.i32Const(3), Instr.localSet(VB_TMP),
      ...vbLoadChar(VB_TMP),
      Instr.localGet(VB_C), Instr.i32Const(115), Instr.i32Eq(),
      Instr.localGet(VB_C), Instr.i32Const(83), Instr.i32Eq(), Instr.i32Or(),
      Instr.i32And(),
      // char 4 e/E
      Instr.i32Const(4), Instr.localSet(VB_TMP),
      ...vbLoadChar(VB_TMP),
      Instr.localGet(VB_C), Instr.i32Const(101), Instr.i32Eq(),
      Instr.localGet(VB_C), Instr.i32Const(69), Instr.i32Eq(), Instr.i32Or(),
      Instr.i32And(),
      Instr.if(),
      Instr.i32Const(0), Instr.return(),
      Instr.end(),
      Instr.i32Const(1), Instr.return(),
      Instr.end(),
      Instr.i32Const(1), Instr.return(),
    ),
    '$valToBool',
  )

  // ---- $intToStr(n: i32) -> i64 ----
  // locals: 1=orig 2=ptr 3=data 4=count 5=tmpN 6=digit 7=i 8=j 9=tmpC 10=neg
  const IS_ORIG = 1
  const IS_PTR = 2
  const IS_DATA = 3
  const IS_COUNT = 4
  const IS_TMPN = 5
  const IS_DIG = 6
  const IS_I = 7
  const IS_J = 8
  const IS_TMPC = 9
  const IS_NEG = 10
  const smallIntFastPath: number[] =
    opts.smallIntTableBase !== undefined
      ? cat(
          Instr.localGet(0),
          Instr.i32Const(128),
          Instr.i32Add(),
          Instr.localTee(IS_TMPN),
          Instr.i32Const(1151),
          Instr.i32LeU(),
          Instr.if(),
          Instr.i32Const(opts.smallIntTableBase),
          Instr.localGet(IS_TMPN),
          Instr.i32Const(2),
          Instr.i32Shl(),
          Instr.i32Add(),
          Instr.i32Load(0),
          Instr.i64ExtendI32U(),
          Instr.i64Const(TAG_STR),
          Instr.i64Or(),
          Instr.return(),
          Instr.end(),
        )
      : []
  const intToStr = builder.addFunction(
    '$intToStr',
    [ValType.i32],
    [ValType.i64],
    [ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32],
    cat(
      ...smallIntFastPath,
      Instr.localGet(0), Instr.localSet(IS_ORIG),
      Instr.localGet(0), Instr.i32Const(0), Instr.i32LtS(), Instr.localSet(IS_NEG),
      // ptr = alloc(27)
      Instr.i32Const(27), Instr.call(alloc), Instr.localSet(IS_PTR),
      Instr.localGet(IS_PTR), Instr.i32Const(16), Instr.i32Add(), Instr.localSet(IS_DATA),
      // n==0 fast path
      Instr.localGet(0), Instr.i32Eqz(), Instr.if(),
      Instr.localGet(IS_DATA), Instr.i32Const(48), Instr.i32Store8(),
      Instr.localGet(IS_PTR), Instr.i32Const(1), Instr.i32Store(0),
      Instr.localGet(IS_PTR), Instr.i32Const(7), Instr.i32Store(4),
      Instr.localGet(IS_PTR), Instr.f64Const(0), Instr.f64Store(8),
      Instr.localGet(IS_PTR), Instr.i64ExtendI32U(),
      Instr.i64Const(TAG_STR), Instr.i64Or(),
      Instr.return(),
      Instr.end(),
      // general path
      Instr.i32Const(0), Instr.localSet(IS_COUNT),
      Instr.localGet(0), Instr.localSet(IS_TMPN),
      Instr.block(), Instr.loop(),
      Instr.localGet(IS_TMPN), Instr.i32Eqz(), Instr.br_if(1),
      // digit
      Instr.localGet(IS_NEG), Instr.if(),
      Instr.i32Const(0), Instr.localGet(IS_TMPN), Instr.i32Const(10), Instr.i32RemS(), Instr.i32Sub(),
      Instr.localSet(IS_DIG),
      Instr.else(),
      Instr.localGet(IS_TMPN), Instr.i32Const(10), Instr.i32RemS(), Instr.localSet(IS_DIG),
      Instr.end(),
      Instr.localGet(IS_DATA), Instr.localGet(IS_COUNT), Instr.i32Add(),
      Instr.localGet(IS_DIG), Instr.i32Const(48), Instr.i32Add(),
      Instr.i32Store8(),
      Instr.localGet(IS_COUNT), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(IS_COUNT),
      Instr.localGet(IS_TMPN), Instr.i32Const(10), Instr.i32DivS(), Instr.localSet(IS_TMPN),
      Instr.br(0),
      Instr.end(), Instr.end(),
      // reverse [0, count)
      Instr.i32Const(0), Instr.localSet(IS_I),
      Instr.localGet(IS_COUNT), Instr.i32Const(1), Instr.i32Sub(), Instr.localSet(IS_J),
      Instr.block(), Instr.loop(),
      Instr.localGet(IS_I), Instr.localGet(IS_J), Instr.i32GeS(), Instr.br_if(1),
      Instr.localGet(IS_DATA), Instr.localGet(IS_I), Instr.i32Add(), Instr.i32Load8U(), Instr.localSet(IS_TMPC),
      Instr.localGet(IS_DATA), Instr.localGet(IS_I), Instr.i32Add(),
      Instr.localGet(IS_DATA), Instr.localGet(IS_J), Instr.i32Add(), Instr.i32Load8U(),
      Instr.i32Store8(),
      Instr.localGet(IS_DATA), Instr.localGet(IS_J), Instr.i32Add(),
      Instr.localGet(IS_TMPC),
      Instr.i32Store8(),
      Instr.localGet(IS_I), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(IS_I),
      Instr.localGet(IS_J), Instr.i32Const(1), Instr.i32Sub(), Instr.localSet(IS_J),
      Instr.br(0),
      Instr.end(), Instr.end(),
      // if neg: shift right + '-'
      Instr.localGet(IS_NEG), Instr.if(),
      Instr.localGet(IS_COUNT), Instr.i32Const(1), Instr.i32Sub(), Instr.localSet(IS_J),
      Instr.block(), Instr.loop(),
      Instr.localGet(IS_J), Instr.i32Const(0), Instr.i32LtS(), Instr.br_if(1),
      Instr.localGet(IS_DATA), Instr.localGet(IS_J), Instr.i32Const(1), Instr.i32Add(), Instr.i32Add(),
      Instr.localGet(IS_DATA), Instr.localGet(IS_J), Instr.i32Add(), Instr.i32Load8U(),
      Instr.i32Store8(),
      Instr.localGet(IS_J), Instr.i32Const(1), Instr.i32Sub(), Instr.localSet(IS_J),
      Instr.br(0),
      Instr.end(), Instr.end(),
      Instr.localGet(IS_DATA), Instr.i32Const(45), Instr.i32Store8(),
      Instr.localGet(IS_COUNT), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(IS_COUNT),
      Instr.end(),
      // header
      Instr.localGet(IS_PTR), Instr.localGet(IS_COUNT), Instr.i32Store(0),
      Instr.localGet(IS_PTR), Instr.i32Const(7), Instr.i32Store(4),
      Instr.localGet(IS_PTR), Instr.localGet(IS_ORIG), Instr.f64ConvertI32S(), Instr.f64Store(8),
      // return boxed
      Instr.localGet(IS_PTR), Instr.i64ExtendI32U(),
      Instr.i64Const(TAG_STR), Instr.i64Or(),
    ),
    '$intToStr',
  )

  // ---- $valToString(v: i64) -> i64 ----
  // locals: 1=x f64
  const staticPtrs: StaticStringPtrs = opts.staticStrings ?? {
    truePtr: 0,
    falsePtr: 0,
    nanPtr: 0,
    infPtr: 0,
    negInfPtr: 0,
  }
  const valToString = builder.addFunction(
    '$valToString',
    [ValType.i64],
    [ValType.i64],
    [
      ValType.f64, ValType.f64, ValType.f64,
      ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32,
      ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32,
      ValType.i32, ValType.i32,
    ],
    cat(
      // isString: (v>>48)==0x7ff9 -> return v
      Instr.localGet(0), Instr.i64Const(48n), Instr.i64ShrU(),
      Instr.i64Const(0x7ff9n), Instr.i64Eq(), Instr.if(),
      Instr.localGet(0), Instr.return(), Instr.end(),
      // VAL_EMPTY_STR -> return v
      Instr.localGet(0), Instr.i64Const(VAL_EMPTY_STR), Instr.i64Eq(), Instr.if(),
      Instr.localGet(0), Instr.return(), Instr.end(),
      // singletons -> static strings
      Instr.localGet(0), Instr.i64Const(VAL_TRUE), Instr.i64Eq(), Instr.if(),
      Instr.i64Const(TAG_STR | BigInt(staticPtrs.truePtr >>> 0)), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_FALSE), Instr.i64Eq(), Instr.if(),
      Instr.i64Const(TAG_STR | BigInt(staticPtrs.falsePtr >>> 0)), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_NAN), Instr.i64Eq(), Instr.if(),
      Instr.i64Const(TAG_STR | BigInt(staticPtrs.nanPtr >>> 0)), Instr.return(), Instr.end(),
      Instr.localGet(0), Instr.i64Const(VAL_UNDEFINED), Instr.i64Eq(), Instr.if(),
      Instr.i64Const(VAL_EMPTY_STR), Instr.return(), Instr.end(),
      // number path: x = reinterpret(v)
      Instr.localGet(0), Instr.f64ReinterpretI64(), Instr.localSet(1),
      // NaN (non-canonical payloads) -> "NaN"
      Instr.localGet(1), Instr.localGet(1), Instr.f64Ne(), Instr.if(),
      Instr.i64Const(TAG_STR | BigInt(staticPtrs.nanPtr >>> 0)), Instr.return(), Instr.end(),
      // x == 0.0 (covers +0 and -0) -> "0"
      Instr.localGet(1), Instr.f64Const(0), Instr.f64Eq(), Instr.if(),
      Instr.i32Const(0), Instr.call(intToStr), Instr.return(), Instr.end(),
      // +Infinity
      Instr.localGet(1), Instr.f64Const(Infinity), Instr.f64Eq(), Instr.if(),
      Instr.i64Const(TAG_STR | BigInt(staticPtrs.infPtr >>> 0)), Instr.return(), Instr.end(),
      // -Infinity
      Instr.localGet(1), Instr.f64Const(-Infinity), Instr.f64Eq(), Instr.if(),
      Instr.i64Const(TAG_STR | BigInt(staticPtrs.negInfPtr >>> 0)), Instr.return(), Instr.end(),
      // integer in i32 range? x == trunc(x) && -2147483648 <= x <= 2147483647
      Instr.localGet(1), Instr.localGet(1), Instr.f64Trunc(), Instr.f64Eq(), Instr.if(),
      Instr.localGet(1), Instr.f64Const(-2147483648), Instr.f64Ge(),
      Instr.localGet(1), Instr.f64Const(2147483647), Instr.f64Le(),
      Instr.i32And(), Instr.if(),
      Instr.localGet(1), Instr.i32TruncF64S(), Instr.call(intToStr), Instr.return(),
      Instr.end(),
      Instr.end(),
      // Pure-WASM short-decimal fast path: 1-4 decimal places, bit-exact vs String(x).
      // When |x| in [0.0001, 100000): scaled=x*10000 must be integral and round-trip.
      ...cat(
        Instr.block(),
        // range: skip if |x| < 0.0001 or |x| >= 100000
        Instr.localGet(1), Instr.f64Abs(), Instr.f64Const(0.0001), Instr.f64Lt(), Instr.br_if(0),
        Instr.localGet(1), Instr.f64Abs(), Instr.f64Const(100000), Instr.f64Ge(), Instr.br_if(0),
        // scaled = x * 10000
        Instr.localGet(1), Instr.f64Const(10000), Instr.f64Mul(), Instr.localSet(2),
        // truncScaled = trunc(scaled)
        Instr.localGet(2), Instr.f64Trunc(), Instr.localSet(3),
        // scaled == truncScaled?
        Instr.localGet(2), Instr.localGet(3), Instr.f64Ne(), Instr.br_if(0),
        // truncScaled / 10000 == x?
        Instr.localGet(3), Instr.f64Const(10000), Instr.f64Div(), Instr.localGet(1), Instr.f64Ne(), Instr.br_if(0),
        // neg = x < 0
        Instr.localGet(1), Instr.f64Const(0), Instr.f64Lt(), Instr.localSet(4),
        // u = trunc_s(abs(scaled))
        Instr.localGet(2), Instr.f64Abs(), Instr.i32TruncF64S(), Instr.localSet(5),
        // intPart = u / 10000, fracPart = u % 10000, fracDigits = 4
        Instr.localGet(5), Instr.i32Const(10000), Instr.i32DivU(), Instr.localSet(6),
        Instr.localGet(5), Instr.i32Const(10000), Instr.i32RemU(), Instr.localSet(7),
        Instr.i32Const(4), Instr.localSet(8),
        // strip trailing zeros
        Instr.block(), Instr.loop(),
        Instr.localGet(8), Instr.i32Const(1), Instr.i32Eq(), Instr.br_if(1),
        Instr.localGet(7), Instr.i32Const(10), Instr.i32RemU(), Instr.br_if(1),
        Instr.localGet(7), Instr.i32Const(10), Instr.i32DivU(), Instr.localSet(7),
        Instr.localGet(8), Instr.i32Const(1), Instr.i32Sub(), Instr.localSet(8),
        Instr.br(0),
        Instr.end(), Instr.end(),
        // intLen: digits of intPart (1 if 0)
        Instr.localGet(6), Instr.i32Eqz(), Instr.if(),
        Instr.i32Const(1), Instr.localSet(14),
        Instr.else(),
        Instr.i32Const(0), Instr.localSet(14),
        Instr.localGet(6), Instr.localSet(13),
        Instr.block(), Instr.loop(),
        Instr.localGet(13), Instr.i32Eqz(), Instr.br_if(1),
        Instr.localGet(14), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(14),
        Instr.localGet(13), Instr.i32Const(10), Instr.i32DivU(), Instr.localSet(13),
        Instr.br(0),
        Instr.end(), Instr.end(),
        Instr.end(),
        // len = intLen + fracDigits + 1 + neg
        Instr.localGet(14), Instr.localGet(8), Instr.i32Add(), Instr.i32Const(1), Instr.i32Add(), Instr.localGet(4), Instr.i32Add(), Instr.localSet(9),
        // ptr = alloc(16 + len); data = ptr + 16; header; numCache = x
        Instr.localGet(9), Instr.i32Const(16), Instr.i32Add(), Instr.call(alloc), Instr.localSet(10),
        Instr.localGet(10), Instr.i32Const(16), Instr.i32Add(), Instr.localSet(11),
        Instr.localGet(10), Instr.localGet(9), Instr.i32Store(0),
        Instr.localGet(10), Instr.i32Const(7), Instr.i32Store(4),
        Instr.localGet(10), Instr.localGet(1), Instr.f64Store(8),
        Instr.i32Const(0), Instr.localSet(12),
        // optional '-'
        Instr.localGet(4), Instr.if(),
        Instr.localGet(11), Instr.localGet(12), Instr.i32Add(), Instr.i32Const(45), Instr.i32Store8(),
        Instr.localGet(12), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(12),
        Instr.end(),
        // divisor = 10^(intLen-1)
        Instr.i32Const(1), Instr.localSet(15),
        Instr.i32Const(1), Instr.localSet(13),
        Instr.block(), Instr.loop(),
        Instr.localGet(13), Instr.localGet(14), Instr.i32GeU(), Instr.br_if(1),
        Instr.localGet(15), Instr.i32Const(10), Instr.i32Mul(), Instr.localSet(15),
        Instr.localGet(13), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(13),
        Instr.br(0),
        Instr.end(), Instr.end(),
        // write int digits
        Instr.block(), Instr.loop(),
        Instr.localGet(15), Instr.i32Eqz(), Instr.br_if(1),
        Instr.localGet(6), Instr.localGet(15), Instr.i32DivU(), Instr.localSet(13),
        Instr.localGet(11), Instr.localGet(12), Instr.i32Add(), Instr.localGet(13), Instr.i32Const(48), Instr.i32Add(), Instr.i32Store8(),
        Instr.localGet(12), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(12),
        Instr.localGet(6), Instr.localGet(15), Instr.i32RemU(), Instr.localSet(6),
        Instr.localGet(15), Instr.i32Const(10), Instr.i32DivU(), Instr.localSet(15),
        Instr.br(0),
        Instr.end(), Instr.end(),
        // '.'
        Instr.localGet(11), Instr.localGet(12), Instr.i32Add(), Instr.i32Const(46), Instr.i32Store8(),
        Instr.localGet(12), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(12),
        // frac divisor = 10^(fracDigits-1)
        Instr.i32Const(1), Instr.localSet(15),
        Instr.i32Const(1), Instr.localSet(13),
        Instr.block(), Instr.loop(),
        Instr.localGet(13), Instr.localGet(8), Instr.i32GeU(), Instr.br_if(1),
        Instr.localGet(15), Instr.i32Const(10), Instr.i32Mul(), Instr.localSet(15),
        Instr.localGet(13), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(13),
        Instr.br(0),
        Instr.end(), Instr.end(),
        // write frac digits (zero-padded)
        Instr.block(), Instr.loop(),
        Instr.localGet(15), Instr.i32Eqz(), Instr.br_if(1),
        Instr.localGet(7), Instr.localGet(15), Instr.i32DivU(), Instr.localSet(13),
        Instr.localGet(11), Instr.localGet(12), Instr.i32Add(), Instr.localGet(13), Instr.i32Const(48), Instr.i32Add(), Instr.i32Store8(),
        Instr.localGet(12), Instr.i32Const(1), Instr.i32Add(), Instr.localSet(12),
        Instr.localGet(7), Instr.localGet(15), Instr.i32RemU(), Instr.localSet(7),
        Instr.localGet(15), Instr.i32Const(10), Instr.i32DivU(), Instr.localSet(15),
        Instr.br(0),
        Instr.end(), Instr.end(),
        // return boxed WStr
        Instr.localGet(10), Instr.i64ExtendI32U(), Instr.i64Const(TAG_STR), Instr.i64Or(), Instr.return(),
        Instr.end(),
      ),
      // non-integer / out-of-range
      ...(opts.formatF64FuncIdx !== undefined
        ? cat(
            Instr.localGet(1), Instr.call(opts.formatF64FuncIdx), Instr.return(),
          )
        : cat(
            Instr.localGet(1), Instr.i32TruncF64S(), Instr.call(intToStr),
          )),
    ),
    '$valToString',
  )

  // Reference remaining ABI constants so the unified tag space stays explicit.
  void TAG_COLOR
  void WSTR_HEADER_SIZE
  void WSTR_FLAG_LATIN1
  void WSTR_FLAG_NUM_CACHED
  void WSTR_NUM_STATE_SHIFT
  void WSTR_NUM_STATE_MASK
  void WSTR_NUM_UNCACHED
  void WSTR_NUM_NUMBER
  void WSTR_NUM_NAN
  void WSTR_NUM_WHITESPACE_ZERO
  void WSTR_FLAG_CONS

  return {
    heapPtr, curTargetVarBase, alloc, strFlatten, numCanonical, parseStrToNum, valToNumber, valToBool, intToStr, valToString,
  }
}
