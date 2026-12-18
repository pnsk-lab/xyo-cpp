import { describe, expect, test } from 'bun:test'
import { compileSb3, instantiate } from '../index'
import { CompileError } from '../errors'

type Rec = Record<string, unknown>

let counter = 0
function blk(
  opcode: string,
  opts: {
    next?: string | null
    inputs?: Rec
    fields?: Rec
    shadow?: boolean
    topLevel?: boolean
    mutation?: Rec
    parent?: string | null
  } = {},
): Rec {
  const id = `b${counter++}`
  return {
    _id: id,
    opcode,
    next: opts.next ?? null,
    parent: opts.parent ?? null,
    inputs: opts.inputs ?? {},
    fields: opts.fields ?? {},
    shadow: opts.shadow ?? false,
    topLevel: opts.topLevel ?? false,
    ...(opts.mutation ? { mutation: opts.mutation } : {}),
  }
}

function assemble(blocks: Rec[], extra: Rec = {}): { blocks: Rec; order: string[] } {
  const dict: Rec = {}
  const order: string[] = []
  for (const b of blocks) {
    const id = String(b._id)
    const { _id, ...rest } = b
    dict[id] = rest
    order.push(id)
  }
  return { blocks: { ...dict, ...extra }, order }
}

function lit(v: unknown): unknown[] {
  return [3, [4, v]]
}

function inp(id: string): unknown[] {
  return [2, id]
}

function varBlock(name: string, id: string): Rec {
  return blk('data_variable', { fields: { VARIABLE: [name, id] } })
}

function stageTarget(blocks: Rec, variables: Rec = {}, lists: Rec = {}): Rec {
  return {
    isStage: true,
    name: 'Stage',
    variables,
    lists,
    broadcasts: {},
    blocks,
    currentCostume: 0,
    costumes: [
      {
        name: 'backdrop1',
        bitmapResolution: 1,
        dataFormat: 'svg',
        assetId: 'stagebg',
        md5ext: 'stagebg.svg',
        rotationCenterX: 240,
        rotationCenterY: 180,
      },
    ],
    sounds: [],
    volume: 100,
    layerOrder: 0,
    visible: true,
    x: 0,
    y: 0,
    size: 100,
    direction: 90,
    draggable: false,
    rotationStyle: "don't rotate",
  }
}

function spriteTarget(
  name: string,
  blocks: Rec,
  variables: Rec = {},
  lists: Rec = {},
  sounds: Rec[] = [],
): Rec {
  return {
    isStage: false,
    name,
    variables,
    lists,
    broadcasts: {},
    blocks,
    currentCostume: 0,
    costumes: [
      {
        name: 'costume1',
        bitmapResolution: 1,
        dataFormat: 'svg',
        assetId: `${name}c`,
        md5ext: `${name}c.svg`,
        rotationCenterX: 50,
        rotationCenterY: 50,
        width: 100,
        height: 100,
      },
    ],
    sounds,
    volume: 100,
    layerOrder: 1,
    visible: true,
    x: 0,
    y: 0,
    size: 100,
    direction: 90,
    draggable: false,
    rotationStyle: 'all around',
  }
}

function projectOf(...targets: Rec[]): Rec {
  return { targets, monitors: [], extensions: [] }
}

function flagProject(): { raw: Rec; ids: Rec } {
  // count var on sprite (local), mylist on stage (global)
  const vCount = 'var-count-id'
  const vTotal = 'var-total-id'
  const lMy = 'list-my-id'

  const change = blk('data_changevariableby', {
    fields: { VARIABLE: ['count', vCount] },
    inputs: { VALUE: lit(1) },
  })
  const repeat = blk('control_repeat', {
    inputs: { TIMES: lit(5), SUBSTACK: inp(String(change._id)) },
  })
  const setCount0 = blk('data_setvariableto', {
    fields: { VARIABLE: ['count', vCount] },
    inputs: { VALUE: lit(0) },
  })
  // if (count == 5) add "done" else add "bad"
  const varRep = varBlock('count', vCount)
  const eq = blk('operator_equals', {
    inputs: { OPERAND1: inp(String(varRep._id)), OPERAND2: lit(5) },
  })
  const addDone = blk('data_addtolist', {
    fields: { LIST: ['mylist', lMy] },
    inputs: { VALUE: lit('done') },
  })
  const addBad = blk('data_addtolist', {
    fields: { LIST: ['mylist', lMy] },
    inputs: { VALUE: lit('bad') },
  })
  const ifElse = blk('control_if_else', {
    inputs: {
      CONDITION: inp(String(eq._id)),
      SUBSTACK: inp(String(addDone._id)),
      SUBSTACK2: inp(String(addBad._id)),
    },
  })
  const hat = blk('event_whenflagclicked', { topLevel: true })
  // chain: hat -> setCount0 -> repeat -> ifElse
  const all = [hat, setCount0, repeat, change, ifElse, addDone, addBad, eq, varRep]
  const byId = new Map(all.map((b) => [String(b._id), b]))
  byId.get(String(hat._id))!.next = setCount0._id
  byId.get(String(setCount0._id))!.next = repeat._id
  byId.get(String(repeat._id))!.next = ifElse._id
  void vTotal
  const { blocks } = assemble(all)
  const raw = projectOf(
    stageTarget({}, {}, { [lMy]: ['mylist', []] }),
    spriteTarget('Sprite1', blocks, { [vCount]: ['count', 0] }),
  )
  return { raw, ids: { hat: String(hat._id) } }
}

describe('AOT compilation', () => {
  test('compileSb3 produces valid WASM', () => {
    const { raw } = flagProject()
    const compiled = compileSb3(raw)
    expect(WebAssembly.validate(compiled.wasmBytes)).toBe(true)
    expect(compiled.scripts.length).toBeGreaterThan(0)
    expect(compiled.scripts.some((s) => s.hatOpcode === 'event_whenflagclicked')).toBe(true)
  })

  test('unknown opcode throws CompileError (no interpreter fallback)', () => {
    const bad = blk('totally_made_up_opcode_xyz')
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(bad._id) })
    const { blocks } = assemble([hat, bad])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks))
    expect(() => compileSb3(raw)).toThrow(CompileError)
    try {
      compileSb3(raw)
    } catch (e) {
      expect((e as CompileError).opcode).toBe('totally_made_up_opcode_xyz')
    }
  })

  test('executes variables, loops, if/else and lists end-to-end', () => {
    const { raw } = flagProject()
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(20)
    expect(rt.getVar('count', 'Sprite1')).toBe(5)
    expect(rt.getList('mylist')).toEqual(['done'])
    rt.dispose()
  })

  test('visual forever loop redraws and yields once per step', () => {
    const vId = 'var-forever'
    const move = blk('motion_movesteps', { inputs: { STEPS: lit(1) } })
    const change = blk('data_changevariableby', {
      fields: { VARIABLE: ['n', vId] },
      inputs: { VALUE: lit(1) },
    })
    move.next = change._id
    const forever = blk('control_forever', { inputs: { SUBSTACK: inp(String(move._id)) } })
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(forever._id) })
    const { blocks } = assemble([hat, forever, move, change])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks, { [vId]: ['n', 0] }))
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(5)
    expect(rt.getVar('n', 'Sprite1')).toBe(5)
    rt.dispose()
  })

  test('visual forever loop continues within a step in turbo mode', () => {
    const vId = 'var-forever-turbo'
    const move = blk('motion_movesteps', { inputs: { STEPS: lit(1) } })
    const change = blk('data_changevariableby', {
      fields: { VARIABLE: ['n', vId] },
      inputs: { VALUE: lit(1) },
    })
    move.next = change._id
    const forever = blk('control_forever', { inputs: { SUBSTACK: inp(String(move._id)) } })
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(forever._id) })
    const { blocks } = assemble([hat, forever, move, change])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks, { [vId]: ['n', 0] }))
    const rt = instantiate(compileSb3(raw))
    rt.setTurboMode(true)
    rt.greenFlag()
    rt.step()
    expect(rt.getVar('n', 'Sprite1')).toBeGreaterThan(1)
    rt.dispose()
  })

  test('non-visual forever loops run multiple iterations within one step work budget', () => {
    const vId = 'var-forever-work-budget'
    const change = blk('data_changevariableby', {
      fields: { VARIABLE: ['n', vId] },
      inputs: { VALUE: lit(1) },
    })
    const forever = blk('control_forever', { inputs: { SUBSTACK: inp(String(change._id)) } })
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(forever._id) })
    const { blocks } = assemble([hat, forever, change])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks, { [vId]: ['n', 0] }))
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.step()
    expect(rt.getVar('n', 'Sprite1')).toBeGreaterThan(1)
    rt.dispose()
  })

  test('non-visual repeat loops run multiple iterations within one step work budget', () => {
    const vId = 'var-work-budget'
    const change = blk('data_changevariableby', {
      fields: { VARIABLE: ['n', vId] },
      inputs: { VALUE: lit(1) },
    })
    const repeat = blk('control_repeat', {
      inputs: { TIMES: lit(100), SUBSTACK: inp(String(change._id)) },
    })
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(repeat._id) })
    const { blocks } = assemble([hat, repeat, change])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks, { [vId]: ['n', 0] }))
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.step()
    expect(rt.getVar('n', 'Sprite1')).toBe(100)
    expect(rt.snapshot().threadCount).toBe(0)
    rt.dispose()
  })

  test('broadcast_and_wait and recursive custom blocks (non-warp, yielding)', () => {
    const vX = 'var-x'
    const vTotal = 'var-total'
    // receiver: change x by 10
    const recvChange = blk('data_changevariableby', {
      fields: { VARIABLE: ['x', vX] },
      inputs: { VALUE: lit(10) },
    })
    const recvHat = blk('event_whenbroadcastreceived', {
      topLevel: true,
      next: String(recvChange._id),
      fields: { BROADCAST_OPTION: ['go', 'bc-go'] },
    })
    // procedure countdown(n): if n > 0 { change total by n; repeat 2 {} ; countdown(n-1) }
    const CODE = 'proc-countdown'
    const argRep = blk('procedures_argument_reporter_string_number', {
      fields: { VALUE: ['n'] },
    })
    const gt = blk('operator_gt', {
      inputs: { OPERAND1: inp(String(argRep._id)), OPERAND2: lit(0) },
    })
    const changeTotal = blk('data_changevariableby', {
      fields: { VARIABLE: ['total', vTotal] },
      inputs: { VALUE: inp(String(argRep._id)) },
    })
    // NOTE: same argRep used twice in different input slots would need distinct blocks in real projects;
    // add a second reporter for the recursive call argument.
    const argRep2 = blk('procedures_argument_reporter_string_number', {
      fields: { VALUE: ['n'] },
    })
    const minus1 = blk('operator_subtract', {
      inputs: { NUM1: inp(String(argRep2._id)), NUM2: lit(1) },
    })
    const emptyRepeat = blk('control_repeat', { inputs: { TIMES: lit(2) } })
    const recursiveCall = blk('procedures_call', {
      mutation: {
        proccode: CODE,
        argumentids: JSON.stringify(['arg-n']),
        argumentnames: JSON.stringify(['n']),
        argumentdefaults: JSON.stringify(['0']),
        warp: 'false',
      },
      inputs: { 'arg-n': inp(String(minus1._id)) },
    })
    changeTotal.next = emptyRepeat._id
    const repHolder = emptyRepeat
    repHolder.next = recursiveCall._id
    const ifBlock = blk('control_if', {
      inputs: { CONDITION: inp(String(gt._id)), SUBSTACK: inp(String(changeTotal._id)) },
    })
    ifBlock.next = null
    const defHat = blk('procedures_definition', {
      topLevel: true,
      next: String(ifBlock._id),
      mutation: {
        proccode: CODE,
        argumentids: JSON.stringify(['arg-n']),
        argumentnames: JSON.stringify(['n']),
        argumentdefaults: JSON.stringify(['0']),
        warp: 'false',
      },
    })
    // main: set x 0; set total 0; countdown(3); broadcastandwait "go"
    const setX = blk('data_setvariableto', {
      fields: { VARIABLE: ['x', vX] },
      inputs: { VALUE: lit(0) },
    })
    const setTotal = blk('data_setvariableto', {
      fields: { VARIABLE: ['total', vTotal] },
      inputs: { VALUE: lit(0) },
    })
    const callMain = blk('procedures_call', {
      mutation: {
        proccode: CODE,
        argumentids: JSON.stringify(['arg-n']),
        argumentnames: JSON.stringify(['n']),
        argumentdefaults: JSON.stringify(['0']),
        warp: 'false',
      },
      inputs: { 'arg-n': lit(3) },
    })
    const bcWait = blk('event_broadcastandwait', {
      inputs: { BROADCAST_INPUT: lit('go') },
    })
    const mainHat = blk('event_whenflagclicked', { topLevel: true })
    setX.next = setTotal._id
    setTotal.next = callMain._id
    callMain.next = bcWait._id
    mainHat.next = setX._id
    const all = [
      mainHat,
      setX,
      setTotal,
      callMain,
      bcWait,
      recvHat,
      recvChange,
      defHat,
      ifBlock,
      gt,
      argRep,
      changeTotal,
      emptyRepeat,
      recursiveCall,
      argRep2,
      minus1,
    ]
    const { blocks } = assemble(all)
    const raw = projectOf(
      stageTarget({}),
      spriteTarget('Sprite1', blocks, { [vX]: ['x', 0], [vTotal]: ['total', 0] }),
    )
    const compiled = compileSb3(raw)
    expect(WebAssembly.validate(compiled.wasmBytes)).toBe(true)
    expect(compiled.procedures.length).toBe(1)
    expect(compiled.procedures[0]!.warp).toBe(false)
    const rt = instantiate(compiled)
    rt.greenFlag()
    rt.steps(60)
    // countdown(3): total = 3+2+1 = 6 ; broadcast receiver adds 10 to x afterwards
    expect(rt.getVar('total', 'Sprite1')).toBe(6)
    expect(rt.getVar('x', 'Sprite1')).toBe(10)
    rt.dispose()
  })

  test('warp procedure runs without yielding and watchdog times out on infinite warp loop', () => {
    const vW = 'var-w'
    const CODE = 'proc-warp'
    const change = blk('data_changevariableby', {
      fields: { VARIABLE: ['w', vW] },
      inputs: { VALUE: lit(1) },
    })
    const repeat = blk('control_repeat', {
      inputs: { TIMES: lit(1000), SUBSTACK: inp(String(change._id)) },
    })
    const defHat = blk('procedures_definition', {
      topLevel: true,
      next: String(repeat._id),
      mutation: {
        proccode: CODE,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: 'true',
      },
    })
    const setW = blk('data_setvariableto', {
      fields: { VARIABLE: ['w', vW] },
      inputs: { VALUE: lit(0) },
    })
    const callIt = blk('procedures_call', {
      mutation: {
        proccode: CODE,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: 'true',
      },
    })
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(setW._id) })
    setW.next = callIt._id
    const { blocks } = assemble([hat, setW, callIt, defHat, repeat, change])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks, { [vW]: ['w', 0] }))
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.step(33)
    expect(rt.getVar('w', 'Sprite1')).toBe(1000)
    rt.dispose()

    // infinite warp forever must be killed by the 500ms watchdog
    const CODE2 = 'proc-spin'
    const forever = blk('control_forever', { inputs: {} })
    const defHat2 = blk('procedures_definition', {
      topLevel: true,
      next: String(forever._id),
      mutation: {
        proccode: CODE2,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: true,
      },
    })
    const callSpin = blk('procedures_call', {
      mutation: {
        proccode: CODE2,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: 'true',
      },
    })
    const hat2 = blk('event_whenflagclicked', { topLevel: true, next: String(callSpin._id) })
    const assembled2 = assemble([hat2, callSpin, defHat2, forever])
    const raw2 = projectOf(stageTarget({}), spriteTarget('Sprite1', assembled2.blocks))
    const rt2 = instantiate(compileSb3(raw2))
    rt2.greenFlag()
    expect(() => rt2.step(33)).toThrow(/warp/i)
    rt2.dispose()
  })

  test('non-warp caller resumes after a warp callee yields', () => {
    const vW = 'var-nested-w'
    const vDone = 'var-nested-done'
    const vBefore = 'var-nested-before'
    const INNER = 'proc-nested-warp-inner'
    const OUTER = 'proc-nested-plain-outer'
    const change = blk('data_changevariableby', {
      fields: { VARIABLE: ['w', vW] },
      inputs: { VALUE: lit(1) },
    })
    const repeat = blk('control_repeat', {
      inputs: { TIMES: lit(1_100_000), SUBSTACK: inp(String(change._id)) },
    })
    const innerDef = blk('procedures_definition', {
      topLevel: true,
      next: String(repeat._id),
      mutation: {
        proccode: INNER,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: 'true',
      },
    })
    const changeBefore = blk('data_changevariableby', {
      fields: { VARIABLE: ['before', vBefore] },
      inputs: { VALUE: lit(1) },
    })
    const callInner = blk('procedures_call', {
      mutation: {
        proccode: INNER,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: 'true',
      },
    })
    changeBefore.next = callInner._id
    const setDone = blk('data_setvariableto', {
      fields: { VARIABLE: ['done', vDone] },
      inputs: { VALUE: lit(1) },
    })
    callInner.next = setDone._id
    const outerDef = blk('procedures_definition', {
      topLevel: true,
      next: String(changeBefore._id),
      mutation: {
        proccode: OUTER,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: 'false',
      },
    })
    const callOuter = blk('procedures_call', {
      mutation: {
        proccode: OUTER,
        argumentids: '[]',
        argumentnames: '[]',
        argumentdefaults: '[]',
        warp: 'false',
      },
    })
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(callOuter._id) })
    const { blocks } = assemble([
      hat,
      callOuter,
      outerDef,
      changeBefore,
      callInner,
      setDone,
      innerDef,
      repeat,
      change,
    ])
    const raw = projectOf(
      stageTarget({}),
      spriteTarget('Sprite1', blocks, { [vW]: ['w', 0], [vDone]: ['done', 0], [vBefore]: ['before', 0] }),
    )
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(5)
    expect(rt.getVar('w', 'Sprite1')).toBe(1_100_000)
    expect(rt.getVar('done', 'Sprite1')).toBe(1)
    expect(rt.getVar('before', 'Sprite1')).toBe(1)
    rt.dispose()
  })

  test('wait, ask_and_wait, glide and sound-until-done resume AOT', () => {
    const vDone = 'var-done'
    const vAns = 'var-ans'
    const wait = blk('control_wait', { inputs: { DURATION: lit(0.2) } })
    const setDone = blk('data_setvariableto', {
      fields: { VARIABLE: ['done', vDone] },
      inputs: { VALUE: lit(1) },
    })
    const gl = blk('motion_glidesecstoxy', {
      inputs: { SECS: lit(0.1), X: lit(50), Y: lit(20) },
    })
    const askWait = blk('sensing_askandwait', { inputs: { QUESTION: lit('name?') } })
    const ansRep = blk('sensing_answer')
    const setAns = blk('data_setvariableto', {
      fields: { VARIABLE: ['ans', vAns] },
      inputs: { VALUE: inp(String(ansRep._id)) },
    })
    const sndUntil = blk('sound_playuntil', { inputs: { SOUND: lit('pop') } })
    const setAfter = blk('data_setvariableto', {
      fields: { VARIABLE: ['done', vDone] },
      inputs: { VALUE: lit(2) },
    })
    hatChain([wait, setDone, gl, askWait, setAns, sndUntil, setAfter])
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(wait._id) })
    const { blocks } = assemble([
      hat,
      wait,
      setDone,
      gl,
      askWait,
      setAns,
      ansRep,
      sndUntil,
      setAfter,
    ])
    const raw = projectOf(
      stageTarget({}),
      spriteTarget('Sprite1', blocks, { [vDone]: ['done', 0], [vAns]: ['ans', ''] }, {}, [
        {
          name: 'pop',
          assetId: 'pop',
          md5ext: 'pop.wav',
          dataFormat: 'wav',
          rate: 44100,
          sampleCount: 4410,
        },
      ]),
    )
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(2, 33) // ~66ms < 200ms wait
    expect(rt.getVar('done', 'Sprite1')).toBe(0)
    rt.steps(10, 33) // wait + glide done, now blocked on ask
    expect(rt.getVar('done', 'Sprite1')).toBe(1)
    const tgt = rt.getTarget('Sprite1')!
    expect(tgt.x).toBe(50)
    expect(tgt.y).toBe(20)
    rt.postAnswer('hello')
    rt.steps(20, 33) // ask completes, sound (0.1s) completes
    expect(rt.getVar('ans', 'Sprite1')).toBe('hello')
    expect(rt.getVar('done', 'Sprite1')).toBe(2)
    rt.dispose()
  })

  test('clones, motion, pen and compose()', () => {
    const cloneSetX = blk('motion_setx', { inputs: { X: lit(60) } })
    const cloneHat = blk('control_start_as_clone', { topLevel: true, next: String(cloneSetX._id) })
    const gotoXY = blk('motion_gotoxy', { inputs: { X: lit(-100), Y: lit(0) } })
    const penDown = blk('pen_pendown')
    const setPen = blk('pen_setpencolortovalue', { inputs: { COLOR: lit('#ff0000') } })
    const move = blk('motion_movesteps', { inputs: { STEPS: lit(200) } })
    const penUp = blk('pen_penup')
    const cloneOf = blk('control_create_clone_of', { inputs: { TO: lit('_myself_') } })
    const showB = blk('looks_show')
    hatChain([gotoXY, penDown, setPen, move, penUp, cloneOf, showB])
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(gotoXY._id) })
    const { blocks } = assemble([
      hat,
      gotoXY,
      penDown,
      setPen,
      move,
      penUp,
      cloneOf,
      showB,
      cloneHat,
      cloneSetX,
    ])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks))
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(5)
    const tgt = rt.getTarget('Sprite1')!
    expect(tgt.x).toBeCloseTo(100, 5)
    const snap = rt.snapshot() as { targets: Array<Record<string, unknown>> }
    const clones = snap.targets.filter((t) => t.isClone === true)
    expect(clones.length).toBe(1)
    expect(clones[0]!.x).toBe(60)
    const frame = rt.compose()
    expect(frame.width).toBe(480)
    expect(frame.height).toBe(360)
    expect(frame.rgba).toBeInstanceOf(Uint8ClampedArray)
    // size-1 pen lines are pixel-aligned half a scratch pixel upward: scratch (-50, 1) -> canvas (190, 179)
    const idx = (179 * 480 + 190) * 4
    expect([frame.rgba[idx], frame.rgba[idx + 1], frame.rgba[idx + 2]]).toEqual([255, 0, 0])
    rt.dispose()
  })

  test('while, repeat_until and for_each loops', () => {
    const vN = 'var-while-n'
    const vM = 'var-until-m'
    const vItem = 'var-item'
    const vSum = 'var-sum'
    const lNums = 'list-nums'

    // while (n < 3) change n by 1
    const nRep = varBlock('n', vN)
    const nLt = blk('operator_lt', {
      inputs: { OPERAND1: inp(String(nRep._id)), OPERAND2: lit(3) },
    })
    const nInc = blk('data_changevariableby', {
      fields: { VARIABLE: ['n', vN] },
      inputs: { VALUE: lit(1) },
    })
    const whileBlk = blk('control_while', {
      inputs: { CONDITION: inp(String(nLt._id)), SUBSTACK: inp(String(nInc._id)) },
    })

    // repeat_until (m >= 4) change m by 1
    const mRep = varBlock('m', vM)
    const mGe = blk('operator_gt', {
      inputs: { OPERAND1: inp(String(mRep._id)), OPERAND2: lit(3) },
    })
    const mInc = blk('data_changevariableby', {
      fields: { VARIABLE: ['m', vM] },
      inputs: { VALUE: lit(1) },
    })
    const untilBlk = blk('control_repeat_until', {
      inputs: { CONDITION: inp(String(mGe._id)), SUBSTACK: inp(String(mInc._id)) },
    })

    // for each item in nums: change sum by item
    const itemRep = varBlock('item', vItem)
    const sumInc = blk('data_changevariableby', {
      fields: { VARIABLE: ['sum', vSum] },
      inputs: { VALUE: inp(String(itemRep._id)) },
    })
    const forEach = blk('control_for_each', {
      fields: { VARIABLE: ['item', vItem] },
      inputs: { LIST: lit('nums'), SUBSTACK: inp(String(sumInc._id)) },
    })

    hatChain([whileBlk, untilBlk, forEach])
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(whileBlk._id) })
    const { blocks } = assemble([
      hat,
      whileBlk,
      nLt,
      nRep,
      nInc,
      untilBlk,
      mGe,
      mRep,
      mInc,
      forEach,
      sumInc,
      itemRep,
    ])
    const raw = projectOf(
      stageTarget({}, {}, { [lNums]: ['nums', [10, 20, 30]] }),
      spriteTarget('Sprite1', blocks, {
        [vN]: ['n', 0],
        [vM]: ['m', 0],
        [vItem]: ['item', 0],
        [vSum]: ['sum', 0],
      }),
    )
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(60)
    expect(rt.getVar('n', 'Sprite1')).toBe(3)
    expect(rt.getVar('m', 'Sprite1')).toBe(4)
    expect(rt.getVar('item', 'Sprite1')).toBe(30)
    expect(rt.getVar('sum', 'Sprite1')).toBe(60)
    rt.dispose()
  })

  test('plain broadcast (non-waiting) reaches receiver', () => {
    const vHit = 'var-hit'
    const recvInc = blk('data_changevariableby', {
      fields: { VARIABLE: ['hit', vHit] },
      inputs: { VALUE: lit(1) },
    })
    const recvHat = blk('event_whenbroadcastreceived', {
      topLevel: true,
      next: String(recvInc._id),
      fields: { BROADCAST_OPTION: ['ping', 'bc-ping'] },
    })
    const bc = blk('event_broadcast', { inputs: { BROADCAST_INPUT: lit('ping') } })
    const setHit = blk('data_setvariableto', {
      fields: { VARIABLE: ['hit', vHit] },
      inputs: { VALUE: lit(41) },
    })
    hatChain([setHit, bc])
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(setHit._id) })
    const { blocks } = assemble([hat, setHit, bc, recvHat, recvInc])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks, { [vHit]: ['hit', 0] }))
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(10)
    expect(rt.getVar('hit', 'Sprite1')).toBe(42)
    rt.dispose()
  })

  test('looks blocks: costume, size, say, show/hide', () => {
    const setCostume = blk('looks_switchcostumeto', { inputs: { COSTUME: lit('costume2') } })
    const nextCostume = blk('looks_nextcostume')
    const setSize = blk('looks_setsize', { inputs: { SIZE: lit(150) } })
    const say = blk('looks_say', { inputs: { MESSAGE: lit('hello looks') } })
    const hide = blk('looks_hide')
    const show = blk('looks_show')
    hatChain([setCostume, nextCostume, setSize, say, hide, show])
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(setCostume._id) })
    const { blocks } = assemble([hat, setCostume, nextCostume, setSize, say, hide, show])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks))
    // spriteTarget only declares one costume; add a second so nextCostume is observable
    ;(raw.targets as Rec[])[1]!.costumes = [
      {
        name: 'costume1',
        bitmapResolution: 1,
        dataFormat: 'svg',
        assetId: 'c1',
        md5ext: 'c1.svg',
        rotationCenterX: 50,
        rotationCenterY: 50,
      },
      {
        name: 'costume2',
        bitmapResolution: 1,
        dataFormat: 'svg',
        assetId: 'c2',
        md5ext: 'c2.svg',
        rotationCenterX: 50,
        rotationCenterY: 50,
      },
    ]
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(20)
    const tgt = rt.getTarget('Sprite1')!
    // switch to costume2 (index 1), then next wraps to costume1 (index 0)
    expect(tgt.costumeIndex).toBe(0)
    expect(tgt.size).toBe(150)
    expect(tgt.visible).toBe(true)
    expect((tgt.bubble as Rec).text).toBe('hello looks')
    const frame = rt.compose()
    expect(frame.width).toBe(480)
    expect(frame.height).toBe(360)
    expect(frame.rgba.length).toBe(480 * 360 * 4)
    rt.dispose()
  })

  test('dynamic nested index in list replace/item/insert preserves value and renders pen RGB', () => {
    // Regression test for emitListStoreInline temporary local clobbering:
    // INDEX evaluates a variable + list lookup expression while ITEM evaluates
    // a distinct floating-point RGB value, then draws a colored pen pixel.
    const idxInit = blk('data_setvariableto', {
      fields: { VARIABLE: ['idx', 'v_idx'] },
      inputs: { VALUE: lit(1) },
    })
    const add1 = blk('data_addtolist', {
      fields: { LIST: ['R', 'l_R'] },
      inputs: { ITEM: lit(0) },
    })
    const add2 = blk('data_addtolist', {
      fields: { LIST: ['R', 'l_R'] },
      inputs: { ITEM: lit(0) },
    })
    const addIdx = blk('data_addtolist', {
      fields: { LIST: ['idxMap', 'l_idxMap'] },
      inputs: { ITEM: lit(2) },
    })
    // Dynamic INDEX = item (idx) of [idxMap] (= 2)
    const idxVar = blk('data_variable', { fields: { VARIABLE: ['idx', 'v_idx'] } })
    const dynIndex = blk('data_itemoflist', {
      fields: { LIST: ['idxMap', 'l_idxMap'] },
      inputs: { INDEX: inp(String(idxVar._id)) },
    })
    // Dynamic ITEM = (0.25 + 0.5) = 0.75
    const dynVal = blk('operator_add', {
      inputs: { NUM1: lit(0.25), NUM2: lit(0.5) },
    })
    const rep = blk('data_replaceitemoflist', {
      fields: { LIST: ['R', 'l_R'] },
      inputs: { INDEX: inp(String(dynIndex._id)), ITEM: inp(String(dynVal._id)) },
    })
    // Read back item (item (idx) of [idxMap]) of [R] into var 'out'
    const idxVar2 = blk('data_variable', { fields: { VARIABLE: ['idx', 'v_idx'] } })
    const dynIndex2 = blk('data_itemoflist', {
      fields: { LIST: ['idxMap', 'l_idxMap'] },
      inputs: { INDEX: inp(String(idxVar2._id)) },
    })
    const readBack = blk('data_itemoflist', {
      fields: { LIST: ['R', 'l_R'] },
      inputs: { INDEX: inp(String(dynIndex2._id)) },
    })
    const setOut = blk('data_setvariableto', {
      fields: { VARIABLE: ['out', 'v_out'] },
      inputs: { VALUE: inp(String(readBack._id)) },
    })
    // Draw a blue-ish pixel using the computed value: color = round(out * 255) = 191 (0x0000BF)
    const outVar = blk('data_variable', { fields: { VARIABLE: ['out', 'v_out'] } })
    const mul255 = blk('operator_multiply', {
      inputs: { NUM1: inp(String(outVar._id)), NUM2: lit(255) },
    })
    const roundColor = blk('operator_round', { inputs: { NUM: inp(String(mul255._id)) } })
    const setColor = blk('pen_setPenColorToColor', { inputs: { COLOR: inp(String(roundColor._id)) } })
    const setSize = blk('pen_setPenSizeTo', { inputs: { SIZE: lit(1) } })
    const hide = blk('looks_hide')
    const gotoOrigin = blk('motion_gotoxy', { inputs: { X: lit(0), Y: lit(0) } })
    const penDown = blk('pen_penDown')
    const penUp = blk('pen_penUp')

    const chain = [idxInit, add1, add2, addIdx, rep, setOut, hide, setColor, setSize, gotoOrigin, penDown, penUp]
    hatChain(chain)
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(idxInit._id) })
    const { blocks } = assemble([
      hat,
      ...chain,
      idxVar,
      dynIndex,
      dynVal,
      idxVar2,
      dynIndex2,
      readBack,
      outVar,
      mul255,
      roundColor,
    ])
    const raw = projectOf(
      stageTarget({}, { v_idx: ['idx', 0], v_out: ['out', 0] }, { l_R: ['R', []], l_idxMap: ['idxMap', []] }),
      spriteTarget('Sprite1', blocks),
    )
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(5)

    // Value must be 0.75, NOT clobbered to index 2!
    expect(rt.getList('R')).toEqual([0, 0.75])
    expect(rt.getVar('out')).toBe(0.75)

    // Pen pixel at Scratch (0, 0) -> canvas (240, 179) must be RGB(0, 0, 191)
    const frame = rt.compose()
    const off = (179 * 480 + 240) * 4
    expect(frame.rgba[off]).toBe(0)
    expect(frame.rgba[off + 1]).toBe(0)
    expect(frame.rgba[off + 2]).toBe(191)
    expect(frame.rgba[off + 3]).toBe(255)
    rt.dispose()
  })

  test('str_join regression: repeated joins do not corrupt heap or output list', () => {
    // Mirrors scratch-bench `k_str_join`: `s = ''` then `repeat N { s = join(s, 'ab') }`,
    // followed by a bench-style `join` + `add to output` that exercises host
    // allocations (formatF64) after heavy WASM-side bump allocation.
    // Without unified host/WASM heap pointers the host allocation clobbers live
    // WStr data and the output list receives `number 0` (or traps with OOB).
    const vS = 'var-s'
    const lOut = 'list-output'
    const sVar = varBlock('s', vS)
    const abText = blk('text', { fields: { TEXT: ['ab', null] } })
    const join = blk('operator_join', {
      inputs: { STRING1: inp(String(sVar._id)), STRING2: inp(String(abText._id)) },
    })
    const setJoin = blk('data_setvariableto', {
      fields: { VARIABLE: ['s', vS] },
      inputs: { VALUE: inp(String(join._id)) },
    })
    const setEmpty = blk('data_setvariableto', {
      fields: { VARIABLE: ['s', vS] },
      inputs: { VALUE: lit('') },
    })
    const repeat = blk('control_repeat', {
      inputs: { TIMES: lit(5000), SUBSTACK: inp(String(setJoin._id)) },
    })
    const sVar2 = varBlock('s', vS)
    const halfText = blk('math_number', { fields: { NUM: [0.5, null] } })
    const joinTail = blk('operator_join', {
      inputs: { STRING1: inp(String(sVar2._id)), STRING2: inp(String(halfText._id)) },
    })
    const addOut = blk('data_addtolist', {
      fields: { LIST: ['output', lOut] },
      inputs: { ITEM: inp(String(joinTail._id)) },
    })
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(setEmpty._id) })
    hatChain([setEmpty, repeat, addOut])
    // repeat body has no next (single-statement substack)
    setJoin.next = null
    const { blocks } = assemble([hat, setEmpty, repeat, setJoin, sVar, abText, join, addOut, sVar2, halfText, joinTail])
    const raw = projectOf(
      stageTarget({}, { [vS]: ['s', ''] }, { [lOut]: ['output', []] }),
      spriteTarget('Sprite1', blocks),
    )
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(10)
    // Final string is 'ab' * 5000 (10000 chars); output must hold the string itself.
    expect(rt.getVar('s')).toBe('ab'.repeat(5000))
    const out = rt.getList('output')
    expect(Array.isArray(out)).toBe(true)
    expect(out!.length).toBe(1)
    expect(typeof out![0]).toBe('string')
    // join(s, 0.5) exercises $valToString -> formatF64 (host allocation) after
    // heavy WASM-side bump allocation; the unified heap must survive it.
    expect((out![0] as string).length).toBe(10003)
    expect(out![0]).toBe(`${'ab'.repeat(5000)}0.5`)
    // Host and WASM heap pointers must stay unified (no stale bump pointer).
    const host = rt.host as unknown as Record<string, unknown>
    const heapPtr = host['heapPtr'] as number
    const exportsMap = host['exportsMap'] as Record<string, unknown>
    const hg = exportsMap?.['$heapPtr'] as WebAssembly.Global | undefined
    expect(hg).toBeDefined()
    expect((hg!.value as number) >>> 0).toBe((heapPtr as number) >>> 0)
    rt.dispose()
  })

  test('create_clone after WASM fast change x/y inherits updated coordinates', () => {
    const gotoStart = blk('motion_gotoxy', { inputs: { X: lit(-100), Y: lit(25) } })
    const clone1 = blk('control_create_clone_of', { inputs: { CLONE_OPTION: lit('_myself_') } })
    const dy1 = blk('motion_changeyby', { inputs: { DY: lit(-40) } })
    const dx1 = blk('motion_changexby', { inputs: { DX: lit(15) } })
    const clone2 = blk('control_create_clone_of', { inputs: { CLONE_OPTION: lit('_myself_') } })
    const dy2 = blk('motion_changeyby', { inputs: { DY: lit(-50) } })
    const clone3 = blk('control_create_clone_of', { inputs: { CLONE_OPTION: lit('_myself_') } })
    const chain = [gotoStart, clone1, dy1, dx1, clone2, dy2, clone3]
    hatChain(chain)
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(gotoStart._id) })
    const { blocks } = assemble([hat, ...chain])
    const raw = projectOf(stageTarget({}), spriteTarget('Sprite1', blocks))
    const rt = instantiate(compileSb3(raw))
    rt.greenFlag()
    rt.steps(5)

    const clones = rt
      .snapshot()
      .targets.filter((t) => t.name === 'Sprite1' && t.isClone)
      .map((t) => [t.x, t.y])
    expect(clones).toEqual([
      [-100, 25],
      [-85, -15],
      [-85, -65],
    ])
    rt.dispose()
  })

  test('list item vs single-char equals (Paper Minecraft DoSkySea regression)', () => {
    // Regression: `item of _BLOCK_DATA == "Y"` (heap list item vs static
    // single-char) always returned false via `$valCompare`, stalling
    // Generator.DoSkySea with `_Level.length=25600` and `i_z3` underflowing
    // to -3.7B. Root cause was `isNumericResultSpec` treating all
    // `data_itemoflist` as provably numeric, making `var == "c"` fusion
    // return constant false, plus missing list-item-vs-char fusion to bypass
    // buggy `$valCompare` heap-vs-static single-char path.
    // Minimal repro: Stage list ["N","Y"], item 2 == "Y" should be true.
    // Build clearly: hat -> set r1 = (item2 == "Y"), set r2 = (item1 == "N"), etc.
    const item2 = blk('data_itemoflist', {
      fields: { LIST: ['L', 'lid2'] },
      inputs: { INDEX: lit(2) },
    });
    const eq2Y = blk('operator_equals', {
      inputs: { OPERAND1: inp(String(item2._id)), OPERAND2: lit('Y') },
    });
    const setR1 = blk('data_setvariableto', {
      fields: { VARIABLE: ['r1', 'vid-r1'] },
      inputs: { VALUE: inp(String(eq2Y._id)) },
    });
    const item1 = blk('data_itemoflist', {
      fields: { LIST: ['L', 'lid2'] },
      inputs: { INDEX: lit(1) },
    });
    const eq1N = blk('operator_equals', {
      inputs: { OPERAND1: inp(String(item1._id)), OPERAND2: lit('N') },
    });
    const setR2 = blk('data_setvariableto', {
      fields: { VARIABLE: ['r2', 'vid-r2'] },
      inputs: { VALUE: inp(String(eq1N._id)) },
    });
    const item1Y = blk('data_itemoflist', {
      fields: { LIST: ['L', 'lid2'] },
      inputs: { INDEX: lit(1) },
    });
    const eq1Y = blk('operator_equals', {
      inputs: { OPERAND1: inp(String(item1Y._id)), OPERAND2: lit('Y') },
    });
    const setR3 = blk('data_setvariableto', {
      fields: { VARIABLE: ['r3', 'vid-r3'] },
      inputs: { VALUE: inp(String(eq1Y._id)) },
    });
    const chain = [setR1, setR2, setR3];
    hatChain(chain);
    const hat = blk('event_whenflagclicked', { topLevel: true, next: String(setR1._id) });
    const { blocks } = assemble([hat, ...chain, item2, eq2Y, item1, eq1N, item1Y, eq1Y]);
    const raw = projectOf(
      stageTarget({}, {}, { lid2: ['L', ['N', 'Y']] }),
      spriteTarget('Sprite1', blocks, {
        'vid-r1': ['r1', 0],
        'vid-r2': ['r2', 0],
        'vid-r3': ['r3', 0],
      }),
    );
    const rt = instantiate(compileSb3(raw));
    rt.greenFlag();
    rt.steps(5);
    // item 2 ("Y") == "Y" should be true (was false before fix)
    expect(rt.getVar('r1', 'Sprite1')).toBe(true);
    // item 1 ("N") == "N" should be true (was false before fix)
    expect(rt.getVar('r2', 'Sprite1')).toBe(true);
    // item 1 ("N") == "Y" should be false
    expect(rt.getVar('r3', 'Sprite1')).toBe(false);
    rt.dispose();
  });
})

function hatChain(blocks: Rec[]): void {
  for (let i = 0; i + 1 < blocks.length; i++) {
    blocks[i]!.next = blocks[i + 1]!._id
  }
}
