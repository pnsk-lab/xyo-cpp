export const ValType = {
  i32: 0x7f,
  i64: 0x7e,
  f32: 0x7d,
  f64: 0x7c,
  void: 0x40,
} as const

export type ValType = (typeof ValType)[keyof typeof ValType]

export const Op = {
  unreachable: 0x00,
  nop: 0x01,
  block: 0x02,
  loop: 0x03,
  if: 0x04,
  else: 0x05,
  end: 0x0b,
  br: 0x0c,
  br_if: 0x0d,
  br_table: 0x0e,
  return: 0x0f,
  call: 0x10,
  drop: 0x1a,
  select: 0x1b,
  localGet: 0x20,
  localSet: 0x21,
  localTee: 0x22,
  globalGet: 0x23,
  globalSet: 0x24,
  i32Load: 0x28,
  i64Load: 0x29,
  f64Load: 0x2b,
  i32Load8U: 0x2d,
  i32Load16U: 0x2f,
  i32Store: 0x36,
  i64Store: 0x37,
  f64Store: 0x39,
  i32Store8: 0x3a,
  i32Store16: 0x3b,
  memorySize: 0x3f,
  memoryGrow: 0x40,
  i32Const: 0x41,
  i64Const: 0x42,
  f64Const: 0x44,
  i32Eqz: 0x45,
  i32Eq: 0x46,
  i32Ne: 0x47,
  i32LtS: 0x48,
  i32LtU: 0x49,
  i32GtS: 0x4a,
  i32GtU: 0x4b,
  i32LeS: 0x4c,
  i32LeU: 0x4d,
  i32GeS: 0x4e,
  i32GeU: 0x4f,
  i64Eqz: 0x50,
  i64Eq: 0x51,
  i64Ne: 0x52,
  f64Eq: 0x61,
  f64Ne: 0x62,
  f64Lt: 0x63,
  f64Gt: 0x64,
  f64Le: 0x65,
  f64Ge: 0x66,
  i32Add: 0x6a,
  i32Sub: 0x6b,
  i32Mul: 0x6c,
  i32DivS: 0x6d,
  i32DivU: 0x6e,
  i32RemS: 0x6f,
  i32RemU: 0x70,
  i32And: 0x71,
  i32Or: 0x72,
  i32Xor: 0x73,
  i32Shl: 0x74,
  i32ShrS: 0x75,
  i32ShrU: 0x76,
  i64Add: 0x7c,
  i64Sub: 0x7d,
  i64Mul: 0x7e,
  i64And: 0x83,
  i64Or: 0x84,
  i64Xor: 0x85,
  i64Shl: 0x86,
  i64ShrS: 0x87,
  i64ShrU: 0x88,
  f64Abs: 0x99,
  f64Neg: 0x9a,
  f64Ceil: 0x9b,
  f64Floor: 0x9c,
  f64Trunc: 0x9d,
  f64Nearest: 0x9e,
  f64Sqrt: 0x9f,
  f64Add: 0xa0,
  f64Sub: 0xa1,
  f64Mul: 0xa2,
  f64Div: 0xa3,
  i32WrapI64: 0xa7,
  i32TruncF64S: 0xaa,
  i64ExtendI32S: 0xac,
  i64ExtendI32U: 0xad,
  f64ConvertI32S: 0xb7,
  f64ConvertI32U: 0xb8,
  f64ConvertI64U: 0xba,
  i64ReinterpretF64: 0xbd,
  f64ReinterpretI64: 0xbf,
} as const

export type Op = (typeof Op)[keyof typeof Op]

const sectionId = {
  type: 1,
  import: 2,
  function: 3,
  memory: 5,
  global: 6,
  export: 7,
  code: 10,
  data: 11,
} as const

const exportKind = {
  func: 0x00,
  memory: 0x02,
  global: 0x03,
} as const

function assertU32(value: number, label: string): void {
  if (!Number.isInteger(value) || value < 0 || value > 0xffffffff) {
    throw new RangeError(`${label} must be an unsigned 32-bit integer: ${value}`)
  }
}

function assertValType(value: number, label: string): void {
  if (!Object.values(ValType).includes(value as ValType)) {
    throw new RangeError(`${label} must be a ValType byte: ${value}`)
  }
}

export function encodeU32(value: number): number[] {
  assertU32(value, 'encodeU32 value')
  const out: number[] = []
  let remaining = value >>> 0
  do {
    let byte = remaining & 0x7f
    remaining >>>= 7
    if (remaining !== 0) byte |= 0x80
    out.push(byte)
  } while (remaining !== 0)
  return out
}

export function encodeS32(value: number): number[] {
  if (!Number.isInteger(value) || value < -0x80000000 || value > 0x7fffffff) {
    throw new RangeError(`encodeS32 value must be a signed 32-bit integer: ${value}`)
  }
  const out: number[] = []
  let remaining = value | 0
  let more = true
  while (more) {
    let byte = remaining & 0x7f
    remaining >>= 7
    const signBitSet = (byte & 0x40) !== 0
    if ((remaining === 0 && !signBitSet) || (remaining === -1 && signBitSet)) {
      more = false
    } else {
      byte |= 0x80
    }
    out.push(byte)
  }
  return out
}

export function encodeS64(value: bigint): number[] {
  let remaining = BigInt.asIntN(64, value)
  const out: number[] = []
  let more = true
  while (more) {
    let byte = Number(remaining & 0x7fn)
    remaining >>= 7n
    const signBitSet = (byte & 0x40) !== 0
    if ((remaining === 0n && !signBitSet) || (remaining === -1n && signBitSet)) {
      more = false
    } else {
      byte |= 0x80
    }
    out.push(byte)
  }
  return out
}

export function encodeF64(value: number): number[] {
  const buffer = new ArrayBuffer(8)
  new DataView(buffer).setFloat64(0, value, true)
  return [...new Uint8Array(buffer)]
}

export function encodeString(value: string): number[] {
  const bytes = new TextEncoder().encode(value)
  return [...encodeU32(bytes.length), ...bytes]
}

function appendBytes(dst: number[], src: readonly number[]): void {
  for (let i = 0; i < src.length; i++) dst.push(src[i]!)
}

export function encodeVec(items: readonly (number | readonly number[])[]): number[] {
  const out = encodeU32(items.length)
  for (const item of items) {
    if (typeof item === 'number') out.push(item)
    else appendBytes(out, item)
  }
  return out
}

export function encodeSection(id: number, payload: readonly number[]): number[] {
  assertU32(id, 'section id')
  const out = [id]
  appendBytes(out, encodeU32(payload.length))
  appendBytes(out, payload)
  return out
}

export function encodeBlockType(blockType: number = ValType.void): number[] {
  assertU32(blockType < 0 ? blockType + 0x100000000 : blockType, 'block type')
  if (blockType < 0 || Object.values(ValType).includes(blockType as ValType)) {
    return [blockType & 0xff]
  }
  return encodeS32(blockType)
}

function op0(opcode: number): number[] {
  return [opcode]
}

function opU32(opcode: number, operand: number): number[] {
  return [opcode, ...encodeU32(operand)]
}

export function unreachable(): number[] {
  return op0(Op.unreachable)
}

export function nop(): number[] {
  return op0(Op.nop)
}

export function block(blockType: number = ValType.void): number[] {
  return [Op.block, ...encodeBlockType(blockType)]
}

export function loop(blockType: number = ValType.void): number[] {
  return [Op.loop, ...encodeBlockType(blockType)]
}

export function if_(blockType: number = ValType.void): number[] {
  return [Op.if, ...encodeBlockType(blockType)]
}

export function else_(): number[] {
  return op0(Op.else)
}

export function end(): number[] {
  return op0(Op.end)
}

export function br(depth: number): number[] {
  return opU32(Op.br, depth)
}

export function br_if(depth: number): number[] {
  return opU32(Op.br_if, depth)
}

export function br_table(targets: readonly number[], defaultTarget: number): number[] {
  return [
    Op.br_table,
    ...encodeVec(targets.map((target) => encodeU32(target))),
    ...encodeU32(defaultTarget),
  ]
}

export function return_(): number[] {
  return op0(Op.return)
}

export function call(funcIdx: number): number[] {
  return opU32(Op.call, funcIdx)
}

export function drop(): number[] {
  return op0(Op.drop)
}

export function select(): number[] {
  return op0(Op.select)
}

function opMem(opcode: number, offset = 0, align = 0): number[] {
  return [opcode, ...encodeU32(align), ...encodeU32(offset)]
}

export function i32Load(offset = 0): number[] {
  return opMem(Op.i32Load, offset, 2)
}

export function i64Load(offset = 0): number[] {
  return opMem(Op.i64Load, offset, 3)
}

export function f64Load(offset = 0): number[] {
  return opMem(Op.f64Load, offset, 3)
}

export function i32Load8U(offset = 0): number[] {
  return opMem(Op.i32Load8U, offset, 0)
}

export function i32Load16U(offset = 0): number[] {
  return opMem(Op.i32Load16U, offset, 1)
}

export function i32Store(offset = 0): number[] {
  return opMem(Op.i32Store, offset, 2)
}

export function i64Store(offset = 0): number[] {
  return opMem(Op.i64Store, offset, 3)
}

export function f64Store(offset = 0): number[] {
  return opMem(Op.f64Store, offset, 3)
}

export function i32Store8(offset = 0): number[] {
  return opMem(Op.i32Store8, offset, 0)
}

export function i32Store16(offset = 0): number[] {
  return opMem(Op.i32Store16, offset, 1)
}

export function memorySize(): number[] {
  return [Op.memorySize, 0x00]
}

export function memoryGrow(): number[] {
  return [Op.memoryGrow, 0x00]
}

export function localGet(idx: number): number[] {
  return opU32(Op.localGet, idx)
}

export function localSet(idx: number): number[] {
  return opU32(Op.localSet, idx)
}

export function localTee(idx: number): number[] {
  return opU32(Op.localTee, idx)
}

export function globalGet(idx: number): number[] {
  return opU32(Op.globalGet, idx)
}

export function globalSet(idx: number): number[] {
  return opU32(Op.globalSet, idx)
}

export function i32Const(value: number): number[] {
  return [Op.i32Const, ...encodeS32(value)]
}

export function i64Const(value: bigint): number[] {
  return [Op.i64Const, ...encodeS64(value)]
}

export function f64Const(value: number): number[] {
  return [Op.f64Const, ...encodeF64(value)]
}

export function i32Eqz(): number[] {
  return op0(Op.i32Eqz)
}
export function i32Eq(): number[] {
  return op0(Op.i32Eq)
}
export function i32Ne(): number[] {
  return op0(Op.i32Ne)
}
export function i32LtS(): number[] {
  return op0(Op.i32LtS)
}
export function i32LtU(): number[] {
  return op0(Op.i32LtU)
}
export function i32GtS(): number[] {
  return op0(Op.i32GtS)
}
export function i32GtU(): number[] {
  return op0(Op.i32GtU)
}
export function i32LeS(): number[] {
  return op0(Op.i32LeS)
}
export function i32LeU(): number[] {
  return op0(Op.i32LeU)
}
export function i32GeS(): number[] {
  return op0(Op.i32GeS)
}
export function i32GeU(): number[] {
  return op0(Op.i32GeU)
}
export function i64Eqz(): number[] {
  return op0(Op.i64Eqz)
}
export function i64Eq(): number[] {
  return op0(Op.i64Eq)
}
export function i64Ne(): number[] {
  return op0(Op.i64Ne)
}
export function i32Add(): number[] {
  return op0(Op.i32Add)
}
export function i32Sub(): number[] {
  return op0(Op.i32Sub)
}
export function i32Mul(): number[] {
  return op0(Op.i32Mul)
}
export function i32DivS(): number[] {
  return op0(Op.i32DivS)
}
export function i32DivU(): number[] {
  return op0(Op.i32DivU)
}
export function i32RemS(): number[] {
  return op0(Op.i32RemS)
}
export function i32RemU(): number[] {
  return op0(Op.i32RemU)
}
export function i32And(): number[] {
  return op0(Op.i32And)
}
export function i32Or(): number[] {
  return op0(Op.i32Or)
}
export function i32Xor(): number[] {
  return op0(Op.i32Xor)
}
export function i32Shl(): number[] {
  return op0(Op.i32Shl)
}
export function i32ShrS(): number[] {
  return op0(Op.i32ShrS)
}
export function i32ShrU(): number[] {
  return op0(Op.i32ShrU)
}
export function i64Add(): number[] {
  return op0(Op.i64Add)
}
export function i64Sub(): number[] {
  return op0(Op.i64Sub)
}
export function i64Mul(): number[] {
  return op0(Op.i64Mul)
}
export function i64And(): number[] {
  return op0(Op.i64And)
}
export function i64Or(): number[] {
  return op0(Op.i64Or)
}
export function i64Xor(): number[] {
  return op0(Op.i64Xor)
}
export function i64Shl(): number[] {
  return op0(Op.i64Shl)
}
export function i64ShrS(): number[] {
  return op0(Op.i64ShrS)
}
export function i64ShrU(): number[] {
  return op0(Op.i64ShrU)
}

export function f64Eq(): number[] {
  return op0(Op.f64Eq)
}
export function f64Ne(): number[] {
  return op0(Op.f64Ne)
}
export function f64Lt(): number[] {
  return op0(Op.f64Lt)
}
export function f64Gt(): number[] {
  return op0(Op.f64Gt)
}
export function f64Le(): number[] {
  return op0(Op.f64Le)
}
export function f64Ge(): number[] {
  return op0(Op.f64Ge)
}
export function f64Add(): number[] {
  return op0(Op.f64Add)
}
export function f64Sub(): number[] {
  return op0(Op.f64Sub)
}
export function f64Mul(): number[] {
  return op0(Op.f64Mul)
}
export function f64Div(): number[] {
  return op0(Op.f64Div)
}
export function f64Abs(): number[] {
  return op0(Op.f64Abs)
}
export function f64Neg(): number[] {
  return op0(Op.f64Neg)
}
export function f64Ceil(): number[] {
  return op0(Op.f64Ceil)
}
export function f64Floor(): number[] {
  return op0(Op.f64Floor)
}
export function f64Trunc(): number[] {
  return op0(Op.f64Trunc)
}
export function f64Nearest(): number[] {
  return op0(Op.f64Nearest)
}
export function f64Sqrt(): number[] {
  return op0(Op.f64Sqrt)
}
export function i32WrapI64(): number[] {
  return op0(Op.i32WrapI64)
}
export function i32TruncF64S(): number[] {
  return op0(Op.i32TruncF64S)
}
export function i64ExtendI32S(): number[] {
  return op0(Op.i64ExtendI32S)
}
export function i64ExtendI32U(): number[] {
  return op0(Op.i64ExtendI32U)
}
export function f64ConvertI32S(): number[] {
  return op0(Op.f64ConvertI32S)
}
export function f64ConvertI32U(): number[] {
  return op0(Op.f64ConvertI32U)
}
export function f64ConvertI64U(): number[] {
  return op0(Op.f64ConvertI64U)
}
export function i64ReinterpretF64(): number[] {
  return op0(Op.i64ReinterpretF64)
}
export function f64ReinterpretI64(): number[] {
  return op0(Op.f64ReinterpretI64)
}

export const Instr = {
  unreachable,
  nop,
  block,
  loop,
  if: if_,
  else: else_,
  end,
  br,
  br_if,
  br_table,
  return: return_,
  call,
  drop,
  select,
  i32Load,
  i64Load,
  f64Load,
  i32Load8U,
  i32Load16U,
  i32Store,
  i64Store,
  f64Store,
  i32Store8,
  i32Store16,
  memorySize,
  memoryGrow,
  localGet,
  localSet,
  localTee,
  globalGet,
  globalSet,
  i32Const,
  i64Const,
  f64Const,
  i32Eqz,
  i32Eq,
  i32Ne,
  i32LtS,
  i32LtU,
  i32GtS,
  i32GtU,
  i32LeS,
  i32LeU,
  i32GeS,
  i32GeU,
  i64Eqz,
  i64Eq,
  i64Ne,
  i32Add,
  i32Sub,
  i32Mul,
  i32DivS,
  i32DivU,
  i32RemS,
  i32RemU,
  i32And,
  i32Or,
  i32Xor,
  i32Shl,
  i32ShrS,
  i32ShrU,
  i64Add,
  i64Sub,
  i64Mul,
  i64And,
  i64Or,
  i64Xor,
  i64Shl,
  i64ShrS,
  i64ShrU,
  f64Eq,
  f64Ne,
  f64Lt,
  f64Gt,
  f64Le,
  f64Ge,
  f64Add,
  f64Sub,
  f64Mul,
  f64Div,
  f64Abs,
  f64Neg,
  f64Ceil,
  f64Floor,
  f64Trunc,
  f64Nearest,
  f64Sqrt,
  i32WrapI64,
  i32TruncF64S,
  i64ExtendI32S,
  i64ExtendI32U,
  f64ConvertI32S,
  f64ConvertI32U,
  f64ConvertI64U,
  i64ReinterpretF64,
  f64ReinterpretI64,
}

export const Ops = Instr

interface FuncType {
  params: number[]
  results: number[]
}

interface FuncImport {
  module: string
  name: string
  typeIdx: number
}

interface DefinedFunc {
  typeIdx: number
  locals: number[]
  body: number[]
}

interface MemoryDef {
  minPages: number
  maxPages?: number
}

interface GlobalDef {
  type: number
  mutable: boolean
  initExpr: number[]
}

interface DataSegmentDef {
  offset: number
  bytes: Uint8Array
}

interface ExportDef {
  name: string
  kind: number
  index: number
}

function encodeLocals(locals: readonly number[]): number[] {
  const groups: { count: number; type: number }[] = []
  for (const localType of locals) {
    assertValType(localType, 'local type')
    const last = groups[groups.length - 1]
    if (last && last.type === localType) last.count += 1
    else groups.push({ count: 1, type: localType })
  }
  const out = encodeU32(groups.length)
  for (const group of groups) out.push(...encodeU32(group.count), group.type)
  return out
}

export class WasmModuleBuilder {
  readonly #types: FuncType[] = []
  readonly #typeIndexByKey = new Map<string, number>()
  readonly #imports: FuncImport[] = []
  readonly #definedFuncs: DefinedFunc[] = []
  readonly #memories: MemoryDef[] = []
  readonly #globals: GlobalDef[] = []
  readonly #dataSegments: DataSegmentDef[] = []
  readonly #exports: ExportDef[] = []
  #nextFuncIdx = 0

  addType(params: number[], results: number[]): number {
    for (const param of params) assertValType(param, 'param type')
    for (const result of results) assertValType(result, 'result type')
    const key = `${params.join(',')}|${results.join(',')}`
    const existing = this.#typeIndexByKey.get(key)
    if (existing !== undefined) return existing
    const typeIdx = this.#types.length
    this.#types.push({ params: [...params], results: [...results] })
    this.#typeIndexByKey.set(key, typeIdx)
    return typeIdx
  }

  addImportFunc(module: string, name: string, params: number[], results: number[]): number {
    const typeIdx = this.addType(params, results)
    const funcIdx = this.#nextFuncIdx
    this.#nextFuncIdx += 1
    this.#imports.push({ module, name, typeIdx })
    return funcIdx
  }

  addMemory(minPages: number, maxPages?: number, exportName?: string): void {
    assertU32(minPages, 'memory min pages')
    if (maxPages !== undefined) {
      assertU32(maxPages, 'memory max pages')
      if (maxPages < minPages) {
        throw new RangeError(`memory max pages (${maxPages}) must be >= min pages (${minPages})`)
      }
    }
    const index = this.#memories.length
    this.#memories.push(maxPages === undefined ? { minPages } : { minPages, maxPages })
    if (exportName !== undefined) {
      this.#exports.push({ name: exportName, kind: exportKind.memory, index })
    }
  }

  addGlobal(type: number, mutable: boolean, initExpr: number[], exportName?: string): number {
    assertValType(type, 'global type')
    const index = this.#globals.length
    this.#globals.push({ type, mutable, initExpr: [...initExpr] })
    if (exportName !== undefined) {
      this.#exports.push({ name: exportName, kind: exportKind.global, index })
    }
    return index
  }

  addDataSegment(offset: number, bytes: Uint8Array): void {
    assertU32(offset, 'data segment offset')
    this.#dataSegments.push({ offset, bytes: Uint8Array.from(bytes) })
  }

  addFunction(
    name: string | null,
    params: number[],
    results: number[],
    locals: number[],
    body: number[],
    exportName?: string,
  ): number {
    const typeIdx = this.addType(params, results)
    const funcIdx = this.#nextFuncIdx
    this.#nextFuncIdx += 1
    encodeLocals(locals)
    this.#definedFuncs.push({ typeIdx, locals: [...locals], body: [...body] })
    const effectiveExportName = exportName ?? name
    if (effectiveExportName !== null && effectiveExportName !== undefined) {
      this.#exports.push({
        name: effectiveExportName,
        kind: exportKind.func,
        index: funcIdx,
      })
    }
    return funcIdx
  }

  build(): Uint8Array {
    const out: number[] = [0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]

    if (this.#types.length > 0) {
      const payload = encodeVec(
        this.#types.map((type) => [
          0x60,
          ...encodeU32(type.params.length),
          ...type.params,
          ...encodeU32(type.results.length),
          ...type.results,
        ]),
      )
      appendBytes(out, encodeSection(sectionId.type, payload))
    }

    if (this.#imports.length > 0) {
      const payload = encodeVec(
        this.#imports.map((imp) => [
          ...encodeString(imp.module),
          ...encodeString(imp.name),
          exportKind.func,
          ...encodeU32(imp.typeIdx),
        ]),
      )
      appendBytes(out, encodeSection(sectionId.import, payload))
    }

    if (this.#definedFuncs.length > 0) {
      const payload = encodeVec(this.#definedFuncs.map((func) => encodeU32(func.typeIdx)))
      appendBytes(out, encodeSection(sectionId.function, payload))
    }

    if (this.#memories.length > 0) {
      const payload = encodeVec(
        this.#memories.map((memory) => [
          memory.maxPages === undefined ? 0x00 : 0x01,
          ...encodeU32(memory.minPages),
          ...(memory.maxPages === undefined ? [] : encodeU32(memory.maxPages)),
        ]),
      )
      appendBytes(out, encodeSection(sectionId.memory, payload))
    }

    if (this.#globals.length > 0) {
      const payload = encodeVec(
        this.#globals.map((g) => [g.type, g.mutable ? 0x01 : 0x00, ...g.initExpr, Op.end]),
      )
      appendBytes(out, encodeSection(sectionId.global, payload))
    }

    if (this.#exports.length > 0) {
      const payload = encodeVec(
        this.#exports.map((exp) => [...encodeString(exp.name), exp.kind, ...encodeU32(exp.index)]),
      )
      appendBytes(out, encodeSection(sectionId.export, payload))
    }

    if (this.#definedFuncs.length > 0) {
      const payload = encodeVec(
        this.#definedFuncs.map((func) => {
          const localsBytes = encodeLocals(func.locals)
          const bodyLen = localsBytes.length + func.body.length + 1
          const entry = encodeU32(bodyLen)
          appendBytes(entry, localsBytes)
          appendBytes(entry, func.body)
          entry.push(Op.end)
          return entry
        }),
      )
      appendBytes(out, encodeSection(sectionId.code, payload))
    }

    if (this.#dataSegments.length > 0) {
      const payload = encodeVec(
        this.#dataSegments.map((seg) => [
          0x00,
          ...i32Const(seg.offset),
          Op.end,
          ...encodeU32(seg.bytes.length),
          ...seg.bytes,
        ]),
      )
      appendBytes(out, encodeSection(sectionId.data, payload))
    }

    return Uint8Array.from(out)
  }
}
