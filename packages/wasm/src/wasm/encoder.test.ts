import { describe, expect, test } from 'bun:test'
import {
  Instr,
  Op,
  ValType,
  WasmModuleBuilder,
  block,
  br,
  br_table,
  call,
  else_,
  encodeF64,
  encodeS32,
  encodeSection,
  encodeString,
  encodeU32,
  encodeVec,
  end,
  f64Add,
  f64Const,
  f64Div,
  f64Mul,
  f64Sqrt,
  f64Sub,
  i32Add,
  i32Const,
  i32Eqz,
  i32LtS,
  if_,
  localGet,
  localSet,
  loop,
} from './encoder'

async function instantiate(
  bytes: Uint8Array,
  imports: WebAssembly.Imports = {},
): Promise<WebAssembly.Instance> {
  expect(WebAssembly.validate(bytes)).toBe(true)
  const { instance } = await WebAssembly.instantiate(bytes, imports)
  return instance
}

function exportedFn<T extends (...args: never[]) => unknown>(
  instance: WebAssembly.Instance,
  name: string,
): T {
  const fn = instance.exports[name]
  if (typeof fn !== 'function') throw new Error(`missing export: ${name}`)
  return fn as T
}

describe('primitive encoders', () => {
  test('ULEB128 and SLEB128', () => {
    expect(encodeU32(0)).toEqual([0])
    expect(encodeU32(127)).toEqual([0x7f])
    expect(encodeU32(300)).toEqual([0xac, 0x02])
    expect(encodeU32(0xffffffff)).toEqual([0xff, 0xff, 0xff, 0xff, 0x0f])

    expect(encodeS32(0)).toEqual([0])
    expect(encodeS32(-1)).toEqual([0x7f])
    expect(encodeS32(63)).toEqual([0x3f])
    expect(encodeS32(64)).toEqual([0xc0, 0x00])
    expect(encodeS32(-64)).toEqual([0x40])
    expect(encodeS32(-65)).toEqual([0xbf, 0x7f])
    expect(encodeS32(-2147483648)).toEqual([0x80, 0x80, 0x80, 0x80, 0x78])
  })

  test('f64, string, vec, and section encoders', () => {
    expect(encodeF64(1)).toEqual([0, 0, 0, 0, 0, 0, 0xf0, 0x3f])
    expect(encodeF64(0)).toHaveLength(8)
    expect(encodeString('env')).toEqual([3, 0x65, 0x6e, 0x76])
    expect(encodeVec([[1, 2], [3]])).toEqual([2, 1, 2, 3])
    expect(encodeVec([ValType.i32, ValType.f64])).toEqual([2, 0x7f, 0x7c])
    expect(encodeSection(1, [0])).toEqual([1, 1, 0])
    expect(Op.f64Add).toBe(0xa0)
    expect(Op.i32TruncF64S).toBe(0xaa)
    expect(Op.f64ConvertI32S).toBe(0xb7)
    expect(Instr.if(ValType.void)).toEqual([Op.if, 0x40])
    expect(Instr.else()).toEqual([Op.else])
    expect(Instr.return()).toEqual([Op.return])
  })

  test('addType deduplicates identical signatures', () => {
    const builder = new WasmModuleBuilder()
    const first = builder.addType([ValType.f64], [ValType.f64])
    const duplicate = builder.addType([ValType.f64], [ValType.f64])
    const different = builder.addType([ValType.i32], [ValType.f64])
    expect(duplicate).toBe(first)
    expect(different).toBe(first + 1)
    expect(WebAssembly.validate(builder.build())).toBe(true)
  })
})

describe('WasmModuleBuilder execution', () => {
  test('basic f64 arithmetic function', async () => {
    const builder = new WasmModuleBuilder()
    builder.addMemory(1, 1, 'memory')
    // calc(a, b) = (a + b) * (a - b) / 2, plus sqrt(a * a + b * b) is
    // exercised through a second exported function below.
    builder.addFunction(
      'calc',
      [ValType.f64, ValType.f64],
      [ValType.f64],
      [],
      [
        ...localGet(0),
        ...localGet(1),
        ...f64Add(),
        ...localGet(0),
        ...localGet(1),
        ...f64Sub(),
        ...f64Mul(),
        ...f64Const(2),
        ...f64Div(),
      ],
    )
    // hypot(a, b) = sqrt(a*a + b*b)
    builder.addFunction(
      'hypot',
      [ValType.f64, ValType.f64],
      [ValType.f64],
      [],
      [
        ...localGet(0),
        ...localGet(0),
        ...f64Mul(),
        ...localGet(1),
        ...localGet(1),
        ...f64Mul(),
        ...f64Add(),
        ...f64Sqrt(),
      ],
    )

    const instance = await instantiate(builder.build())
    const calc = exportedFn<(a: number, b: number) => number>(instance, 'calc')
    const hypot = exportedFn<(a: number, b: number) => number>(instance, 'hypot')

    expect(calc(5, 3)).toBe(8)
    expect(calc(-2, 4)).toBe(-6)
    expect(hypot(3, 4)).toBe(5)

    const memory = instance.exports.memory
    expect(memory).toBeInstanceOf(WebAssembly.Memory)
    expect((memory as WebAssembly.Memory).buffer.byteLength).toBe(65536)
  })

  test('imported host function call', async () => {
    const builder = new WasmModuleBuilder()
    const hostAddIdx = builder.addImportFunc(
      'env',
      'hostAdd',
      [ValType.f64, ValType.f64],
      [ValType.f64],
    )
    expect(hostAddIdx).toBe(0)

    // wrapped(a, b) = hostAdd(a, b) + b * b
    const wrappedIdx = builder.addFunction(
      'wrapped',
      [ValType.f64, ValType.f64],
      [ValType.f64],
      [],
      [
        ...localGet(0),
        ...localGet(1),
        ...call(hostAddIdx),
        ...localGet(1),
        ...localGet(1),
        ...f64Mul(),
        ...f64Add(),
      ],
    )
    expect(wrappedIdx).toBe(1)

    const seen: [number, number][] = []
    const instance = await instantiate(builder.build(), {
      env: {
        hostAdd: (a: number, b: number) => {
          seen.push([a, b])
          return a + b + 100
        },
      },
    })
    const wrapped = exportedFn<(a: number, b: number) => number>(instance, 'wrapped')

    expect(wrapped(2, 3)).toBe(114)
    expect(seen).toEqual([[2, 3]])
  })

  test('resumable state machine using loop + block + br_table', async () => {
    // A step machine whose `state` local is the resume point. Each pass
    // through the loop re-enters dispatch by br_table on `state`:
    //   state 0: acc += 1,   state := 1
    //   state 1: acc += 10,  state := 2
    //   state 2: acc += 100, round += 1;
    //            round < n ? state := 0 (resume) : state := 3 (done)
    //   any other state (incl. 3): exit via br_table default.
    // So run(n) = 111 * n, and run(0) = 0 because the machine never starts.
    const builder = new WasmModuleBuilder()
    // params: n = local 0; locals: state = 1, acc = 2, round = 3
    builder.addFunction(
      'run',
      [ValType.i32],
      [ValType.i32],
      [ValType.i32, ValType.i32, ValType.i32],
      [
        ...i32Const(0),
        ...localSet(1),
        ...i32Const(0),
        ...localSet(2),
        ...i32Const(0),
        ...localSet(3),
        // state := 3 when n == 0
        ...localGet(0),
        ...i32Eqz(),
        ...if_(ValType.void),
        ...i32Const(3),
        ...localSet(1),
        ...end(),
        // block $exit
        ...block(ValType.void),
        // loop $loop
        ...loop(ValType.void),
        // block $case2
        ...block(ValType.void),
        // block $case1
        ...block(ValType.void),
        // block $case0
        ...block(ValType.void),
        ...localGet(1),
        ...br_table([0, 1, 2], 4),
        ...end(),
        // case 0 (depths here: 0=$case1, 1=$case2, 2=$loop)
        ...localGet(2),
        ...i32Const(1),
        ...i32Add(),
        ...localSet(2),
        ...i32Const(1),
        ...localSet(1),
        ...br(2),
        ...end(),
        // case 1 (depths here: 0=$case2, 1=$loop)
        ...localGet(2),
        ...i32Const(10),
        ...i32Add(),
        ...localSet(2),
        ...i32Const(2),
        ...localSet(1),
        ...br(1),
        ...end(),
        // case 2 (depths here: 0=$loop)
        ...localGet(2),
        ...i32Const(100),
        ...i32Add(),
        ...localSet(2),
        ...localGet(3),
        ...i32Const(1),
        ...i32Add(),
        ...localSet(3),
        ...localGet(3),
        ...localGet(0),
        ...i32LtS(),
        ...if_(ValType.void),
        ...i32Const(0),
        ...localSet(1),
        ...else_(),
        ...i32Const(3),
        ...localSet(1),
        ...end(),
        ...br(0),
        ...end(),
        ...end(),
        ...localGet(2),
      ],
    )

    const instance = await instantiate(builder.build())
    const run = exportedFn<(n: number) => number>(instance, 'run')

    expect(run(0)).toBe(0)
    expect(run(1)).toBe(111)
    expect(run(2)).toBe(222)
    expect(run(5)).toBe(555)
  })
})
