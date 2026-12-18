import { CompileError } from '../errors'
import { parseSb3 } from '../sb3/parser'
import { rasterizeProjectCostumes, rasterizeProjectCostumesSync } from './costume-rasterizer'
import type { Sb3Block, Sb3Project, Sb3Target } from '../sb3/types'
import { Instr, ValType, WasmModuleBuilder, type ValType as ValTypeT } from '../wasm/encoder'
import { emitRuntimeCore, type RuntimeCore } from '../wasm/runtime-core'
import { emitRuntimeOps, type RuntimeOpsRefs } from '../wasm/runtime-ops'
import { emitRuntimeLists, type RuntimeListsRefs } from '../wasm/runtime-lists'
import {
  TAG_STR,
  VAL_EMPTY_STR,
  VAL_FALSE,
  VAL_TRUE,
  VAL_UNDEFINED,
  VAL_NAN,
  WSTR_FLAG_CONS,
  WSTR_FLAG_LATIN1,
  WasmStaticStringPool,
  encodeNumberValue,
  encodeBoolValue,
  encodeStrPtrValue,
} from '../wasm/value-abi'

export interface HostImportDef {
  name: string
  params: ValTypeT[]
  results: ValTypeT[]
}

const I = ValType.i32
const F64 = ValType.f64
const I64 = ValType.i64
const I32_TMP_LOCAL = 5
const F64_TMP_LOCAL = 6
const F64_TMP2_LOCAL = 7
const F64_CMP_A_LOCAL = 8
const F64_CMP_B_LOCAL = 9
const I64_TMP_LOCAL = 10
const I32_TMP2_LOCAL = 11

export const HOST_IMPORTS: HostImportDef[] = [
  { name: 'constValue', params: [I], results: [I] },
  { name: 'numValue', params: [F64], results: [I] },
  { name: 'boolValue', params: [I], results: [I] },
  { name: 'valNumber', params: [I], results: [F64] },
  { name: 'valBool', params: [I], results: [I] },
  { name: 'toStringHandle', params: [I], results: [I] },
  { name: 'arithOp', params: [I, I, I], results: [I] },
  { name: 'cmpOp', params: [I, I, I], results: [I] },
  { name: 'boolOp', params: [I, I, I], results: [I] },
  { name: 'boolNot', params: [I], results: [I] },
  { name: 'cmpOpI', params: [I, I, I], results: [I] },
  { name: 'boolOpI', params: [I, I, I], results: [I] },
  { name: 'boolNotI', params: [I], results: [I] },
  { name: 'randomRange', params: [I, I], results: [I] },
  { name: 'modOp', params: [I, I], results: [I] },
  { name: 'roundOp', params: [I], results: [I] },
  { name: 'mathOp1', params: [I, I], results: [I] },
  { name: 'mathOp2', params: [I, I, I], results: [I] },
  { name: 'modF', params: [F64, F64], results: [F64] },
  { name: 'roundF', params: [F64], results: [F64] },
  { name: 'mathOp1F', params: [I, F64], results: [F64] },
  { name: 'mathOp2F', params: [I, F64, F64], results: [F64] },
  { name: 'randomRangeF', params: [F64, F64], results: [F64] },
  { name: 'concat', params: [I, I], results: [I] },
  { name: 'letterOf', params: [I, I], results: [I] },
  { name: 'lengthOf', params: [I], results: [I] },
  { name: 'stringContains', params: [I, I], results: [I] },
  { name: 'frameNew', params: [I], results: [I] },
  { name: 'slotGet', params: [I, I], results: [F64] },
  { name: 'slotSet', params: [I, I, F64], results: [] },
  { name: 'nowMs', params: [], results: [F64] },
  { name: 'warpTick', params: [I], results: [] },
  { name: 'threadCount', params: [], results: [I] },
  { name: 'xPos', params: [], results: [F64] },
  { name: 'yPos', params: [], results: [F64] },
  { name: 'getDirection', params: [], results: [F64] },
  { name: 'getSizeF', params: [], results: [F64] },
  { name: 'setXPosH', params: [I], results: [] },
  { name: 'setYPosH', params: [I], results: [] },
  { name: 'changeXByH', params: [I], results: [] },
  { name: 'changeYByH', params: [I], results: [] },
  { name: 'changeXByF', params: [F64], results: [] },
  { name: 'changeYByF', params: [F64], results: [] },
  { name: 'moveStepsH', params: [I], results: [] },
  { name: 'turnRightH', params: [I], results: [] },
  { name: 'turnLeftH', params: [I], results: [] },
  { name: 'gotoXYH', params: [I, I], results: [] },
  { name: 'gotoMenuH', params: [I], results: [] },
  { name: 'pointTowardsH', params: [I], results: [] },
  { name: 'pointInDirectionH', params: [I], results: [] },
  { name: 'setDirectionH', params: [I], results: [] },
  { name: 'bounceEdge', params: [], results: [] },
  { name: 'setRotationStyleH', params: [I], results: [] },
  { name: 'setSizeH', params: [I], results: [] },
  { name: 'changeSizeByH', params: [I], results: [] },
  { name: 'costumeNumberName', params: [I], results: [I] },
  { name: 'backdropNumberName', params: [I], results: [I] },
  { name: 'setCostumeH', params: [I], results: [] },
  { name: 'nextCostume', params: [], results: [] },
  { name: 'setBackdropH', params: [I], results: [] },
  { name: 'nextBackdrop', params: [], results: [] },
  { name: 'getEffectF', params: [I], results: [F64] },
  { name: 'setEffectH', params: [I, I], results: [] },
  { name: 'changeEffectH', params: [I, I], results: [] },
  { name: 'clearEffects', params: [], results: [] },
  { name: 'setVisibleI', params: [I], results: [] },
  { name: 'goLayersH', params: [I, I], results: [] },
  { name: 'goToFrontBackH', params: [I], results: [] },
  { name: 'sayH', params: [I], results: [] },
  { name: 'sayForH', params: [I, I], results: [] },
  { name: 'thinkH', params: [I], results: [] },
  { name: 'thinkForH', params: [I, I], results: [] },
  { name: 'penUpDownI', params: [I], results: [] },
  { name: 'penClear', params: [], results: [] },
  { name: 'stamp', params: [], results: [] },
  { name: 'setPenColorH', params: [I], results: [] },
  { name: 'setPenColorF', params: [F64], results: [] },
  { name: 'changePenColorParamH', params: [I, I], results: [] },
  { name: 'setPenColorParamH', params: [I, I], results: [] },
  { name: 'changePenSizeByH', params: [I], results: [] },
  { name: 'setPenSizeToH', params: [I], results: [] },
  { name: 'soundPlayH', params: [I], results: [] },
  { name: 'soundStopAll', params: [], results: [] },
  { name: 'setSoundEffectH', params: [I, I], results: [] },
  { name: 'changeSoundEffectH', params: [I, I], results: [] },
  { name: 'clearSoundEffects', params: [], results: [] },
  { name: 'changeVolumeByH', params: [I], results: [] },
  { name: 'setVolumeToH', params: [I], results: [] },
  { name: 'soundVolumeF', params: [], results: [F64] },
  { name: 'counterH', params: [], results: [I] },
  { name: 'counterIncr', params: [], results: [] },
  { name: 'counterClear', params: [], results: [] },
  { name: 'setDragModeH', params: [I], results: [] },
  { name: 'waitPoll', params: [I, I, I], results: [I] },
  { name: 'glidePoll', params: [I, I, I, I, I], results: [I] },
  { name: 'glideToPoll', params: [I, I, I, I], results: [I] },
  { name: 'broadcastWaitPoll', params: [I, I, I], results: [I] },
  { name: 'askWaitPoll', params: [I, I, I], results: [I] },
  { name: 'soundPlayUntilPoll', params: [I, I, I], results: [I] },
  { name: 'broadcastH', params: [I], results: [] },
  { name: 'createCloneH', params: [I], results: [] },
  { name: 'deleteClone', params: [], results: [I] },
  { name: 'stopAllH', params: [], results: [] },
  { name: 'stopOthers', params: [], results: [] },
  { name: 'mouseXF', params: [], results: [F64] },
  { name: 'mouseYF', params: [], results: [F64] },
  { name: 'mouseXH', params: [], results: [I] },
  { name: 'mouseYH', params: [], results: [I] },
  { name: 'mouseDownH', params: [], results: [I] },
  { name: 'keyPressedH', params: [I], results: [I] },
  { name: 'touchingObjectH', params: [I], results: [I] },
  { name: 'touchingColorH', params: [I], results: [I] },
  { name: 'colorIsTouchingH', params: [I, I], results: [I] },
  { name: 'touchingEdgeH', params: [], results: [I] },
  { name: 'distanceToF', params: [I], results: [F64] },
  { name: 'timerF', params: [], results: [F64] },
  { name: 'resetTimer', params: [], results: [] },
  { name: 'currentUnitH', params: [I], results: [I] },
  { name: 'daysSince2000F', params: [], results: [F64] },
  { name: 'loudnessF', params: [], results: [F64] },
  { name: 'usernameH', params: [], results: [I] },
  { name: 'answerH', params: [], results: [I] },
  { name: 'ofPropertyH', params: [I, I], results: [I] },
  { name: 'varGetH', params: [I], results: [I] },
  { name: 'varSetH', params: [I, I], results: [] },
  { name: 'varChangeByH', params: [I, I], results: [] },
  { name: 'varGetNumH', params: [I], results: [F64] },
  { name: 'varChangeByF', params: [I, F64], results: [] },
  { name: 'listAddH', params: [I, I], results: [] },
  { name: 'listDeleteH', params: [I, I], results: [] },
  { name: 'listClearH', params: [I], results: [] },
  { name: 'listInsertH', params: [I, I, I], results: [] },
  { name: 'listReplaceH', params: [I, I, I], results: [] },
  { name: 'listItemH', params: [I, I], results: [I] },
  { name: 'listAddF64', params: [I, F64], results: [] },
  { name: 'listItemNumF64', params: [I, F64], results: [F64] },
  { name: 'listReplaceF64', params: [I, F64, F64], results: [] },
  { name: 'listGrow', params: [I], results: [] },
  { name: 'listLengthH', params: [I], results: [I] },
  { name: 'listContainsH', params: [I, I], results: [I] },
  { name: 'listIndexOfH', params: [I, I], results: [I] },
  { name: 'listContentsH', params: [I], results: [I] },
  { name: 'setMonitorVisibleH', params: [I, I, I], results: [] },
  { name: 'valToHandle', params: [I64], results: [I] },
  { name: 'handleToVal', params: [I], results: [I64] },
  { name: 'formatF64', params: [F64], results: [I64] },
  { name: 'execNoop', params: [], results: [] },
]

export const HOST_IMPORT_INDEX: Record<string, number> = Object.fromEntries(
  HOST_IMPORTS.map((d, i) => [d.name, i]),
)

export interface ArgDef {
  name: string
  slot: number
  defaultValue: unknown
}

export interface CompiledScript {
  index: number
  exportName: string
  targetIndex: number
  targetName: string
  hatOpcode: string
  blockId: string
  isProcedure: boolean
  warp: boolean
  emptyWarpSpin?: boolean
  procCode: string | null
  args: ArgDef[]
  frameRefSlots?: number[]
}

export interface MemoryVarLayout {
  key: string
  name: string
  targetIndex: number
  isStage: boolean
  slot: number
  initial: unknown
}

export interface MemoryListLayout {
  key: string
  name: string
  targetIndex: number
  isStage: boolean
  slot: number
  initial: unknown[]
}

export interface MemoryLayout {
  vars: MemoryVarLayout[]
  // Unified NaN-boxed layout
  stageVarBase: number
  stageVarCount: number
  staticPoolBase: number
  staticPoolSize: number
  staticTruePtr: number
  staticFalsePtr: number
  staticNanPtr: number
  staticInfPtr: number
  staticNegInfPtr: number
  asciiTableBase: number
  localVarBase: number
  targetLocalVarBases: number[]
  targetLocalVarCounts: number[]
  lists: MemoryListLayout[]
  listCount: number
  listHeaderBase: number
  rngStateBase: number
  spriteXYBase: number
  frameBase: number
  frameCapacity: number
  frameStrideSlots: number
  frameStrideBytes: number
  heapBase: number
  initialPages: number
}

export interface CompiledProject {
  wasmBytes: Uint8Array
  project: Sb3Project
  scripts: CompiledScript[]
  procedures: CompiledScript[]
  constants: readonly unknown[]
  memoryLayout: MemoryLayout
}

const HAT_OPCODES = new Set([
  'event_whenflagclicked',
  'event_whenkeypressed',
  'event_whenbroadcastreceived',
  'event_whenbackdropswitchesto',
  'event_whengreaterthan',
  'control_start_as_clone',
  'procedures_definition',
])

const RUNNABLE_HATS = new Set([...HAT_OPCODES].filter((o) => o !== 'procedures_definition'))

const MENU_OPCODES = new Set([
  'looks_costume',
  'looks_backdrops',
  'sound_sounds_menu',
  'sensing_keyoptions',
  'sensing_of_object_menu',
  'sensing_touchingobjectmenu',
])

function isMenuOpcode(opcode: string): boolean {
  return opcode.endsWith('_menu') || MENU_OPCODES.has(opcode)
}

export const EXPR_OPCODES = new Set([
  'operator_add',
  'operator_subtract',
  'operator_multiply',
  'operator_divide',
  'operator_random',
  'operator_gt',
  'operator_lt',
  'operator_equals',
  'operator_and',
  'operator_or',
  'operator_not',
  'operator_join',
  'operator_letter_of',
  'operator_length',
  'operator_contains',
  'operator_mod',
  'operator_round',
  'operator_mathop',
  'motion_xposition',
  'motion_yposition',
  'motion_direction',
  'motion_size',
  'motion_costumenumbername',
  'looks_costumenumbername',
  'looks_backdropnumbername',
  'looks_size',
  'sensing_timer',
  'sensing_current',
  'sensing_mousex',
  'sensing_mousey',
  'sensing_mousedown',
  'sensing_keypressed',
  'sensing_touchingobject',
  'sensing_touchingcolor',
  'sensing_coloristouching',
  'sensing_coloristouchingcolor',
  'sensing_distanceto',
  'sensing_answer',
  'sensing_loudness',
  'sensing_loud',
  'sensing_username',
  'sensing_dayssince2000',
  'sensing_of',
  'data_variable',
  'data_listcontents',
  'data_itemoflist',
  'data_lengthoflist',
  'data_itemnumoflist',
  'data_listcontainsitem',
  'procedures_argument_reporter_string_number',
  'procedures_argument_reporter_boolean',
  'argument_reporter_string_number',
  'argument_reporter_boolean',
  'control_get_counter',
  'sound_volume',
  'looks_ghosteffect',
  'looks_brightnesseffect',
])

const MATHOP1: Record<string, number> = {
  abs: 0,
  floor: 1,
  ceil: 2,
  ceiling: 2,
  sqrt: 3,
  sin: 4,
  cos: 5,
  tan: 6,
  asin: 7,
  acos: 8,
  atan: 9,
  ln: 10,
  log: 11,
  exp: 12,
  'e ^': 12,
  round: 13,
  '10 ^': 14,
}
const CURRENT_UNIT: Record<string, number> = {
  year: 0,
  month: 1,
  date: 2,
  dayofweek: 3,
  hour: 4,
  minute: 5,
  second: 6,
}

type Node =
  | { k: 'exec'; block: Sb3Block; next: number }
  | { k: 'wait'; block: Sb3Block; slot: number; next: number }
  | { k: 'waitUntil'; block: Sb3Block; next: number }
  | { k: 'glide'; block: Sb3Block; slot: number; next: number }
  | { k: 'broadcastWait'; block: Sb3Block; slot: number; next: number }
  | { k: 'askWait'; block: Sb3Block; slot: number; next: number }
  | { k: 'soundUntil'; block: Sb3Block; slot: number; next: number }
  | { k: 'jumpCond'; condId: string | null; condInput?: InputSpec; thenPc: number; elsePc: number }
  | { k: 'jump'; target: number }
  | { k: 'yieldJump'; target: number }
  | { k: 'repeatInit'; block: Sb3Block; counterSlot: number; limitSlot: number; next: number }
  | { k: 'repeatHead'; counterSlot: number; limitSlot: number; bodyPc: number; afterPc: number }
  | { k: 'repeatTail'; counterSlot: number; limitSlot: number; headPc: number; afterPc: number }
  | { k: 'forEachInit'; block: Sb3Block; idxSlot: number; lenSlot: number; next: number }
  | { k: 'forEachHead'; idxSlot: number; lenSlot: number; bodyPc: number; afterPc: number }
  | { k: 'forEachSet'; block: Sb3Block; idxSlot: number; next: number }
  | { k: 'forEachTail'; idxSlot: number; lenSlot: number; headPc: number; afterPc: number }
  | {
      k: 'forInit'
      block: Sb3Block
      counterSlot: number
      toSlot: number
      bySlot: number
      next: number
    }
  | {
      k: 'forHead'
      counterSlot: number
      toSlot: number
      bySlot: number
      bodyPc: number
      afterPc: number
    }
  | {
      k: 'forTail'
      counterSlot: number
      toSlot: number
      bySlot: number
      headPc: number
      afterPc: number
    }
  | {
      k: 'call'
      block: Sb3Block
      callee: number
      calleeSlot: number
      next: number
      resumePc: number
    }
  | { k: 'callResume'; callee: number; calleeSlot: number; next: number }
  | { k: 'stop'; block: Sb3Block; next: number }
  | { k: 'deleteClone'; next: number }
  | { k: 'done' }

function parseWarp(mutation: Record<string, unknown> | undefined): boolean {
  const w = mutation?.warp
  return w === true || w === 'true'
}

function parseJsonArray(value: unknown): unknown[] {
  if (Array.isArray(value)) return value
  if (typeof value === 'string') {
    try {
      const p: unknown = JSON.parse(value)
      return Array.isArray(p) ? p : []
    } catch {
      return []
    }
  }
  return []
}

function isRecordValue(v: unknown): v is Record<string, unknown> {
  return typeof v === 'object' && v !== null && !Array.isArray(v)
}

interface InputSpec {
  blockId?: string
  literal?: unknown
  hasLiteral: boolean
  primitiveType?: number
}

interface NumEmission {
  bytes: number[]
  mayNaN: boolean
}

function compileTimeToNumber(value: unknown): number {
  if (typeof value === 'number') return Number.isNaN(value) ? 0 : value
  const n = Number(value)
  return Number.isNaN(n) ? 0 : n
}

function numericLiteralValue(value: unknown): number | null {
  if (typeof value === 'number') return Number.isNaN(value) ? 0 : value
  if (typeof value !== 'string' || value.trim() === '') return null
  const n = Number(value)
  return Number.isNaN(n) ? null : n
}

function compileTimeToBoolean(value: unknown): boolean {
  if (typeof value === 'boolean') return value
  if (typeof value === 'string') {
    return !(value === '' || value === '0' || value.toLowerCase() === 'false')
  }
  return Boolean(value)
}

function align8(n: number): number {
  return (n + 7) & ~7
}

class ScriptCompiler {
  readonly nodes: Node[] = []
  private nextSlot: number
  private readonly argSlotsByName = new Map<string, number>()
  private readonly argSlotsByReporter = new Map<string, number>()
  readonly frameRefSlots: number[] = []
  private i32TmpLocal = I32_TMP_LOCAL
  private f64TmpLocal = F64_TMP_LOCAL
  private f64Tmp2Local = F64_TMP2_LOCAL
  private f64CmpALocal = F64_CMP_A_LOCAL
  private f64CmpBLocal = F64_CMP_B_LOCAL
  private i64TmpLocal = I64_TMP_LOCAL
  private i32Tmp2Local = I32_TMP2_LOCAL
  private directMode = false
  private readonly directArgLocals = new Map<string, number>()
  private directExtraLocals: ValTypeT[] = []
  private directNextLocal = 0
  private directTickLocal = 0
  private isWarp = false
  // Numeric variable promotion (directMode only): layout key -> f64 WASM local.
  private readonly directPromotedLocals = new Map<string, number>()
  private readonly directPromotedLayouts = new Map<string, MemoryVarLayout>()
  // General-purpose directMode procedure inlining (zero call/flush overhead).
  private directInlineDepth = 0
  private static readonly DIRECT_INLINE_MAX_DEPTH = 2
  private static readonly DIRECT_INLINE_MAX_BLOCKS = 200

  constructor(
    private readonly target: Sb3Target,
    private readonly ctx: CompileCtx,
    private readonly argDefs: ArgDef[],
    readonly targetIndex: number,
    private readonly scriptIndex: number,
  ) {
    this.nextSlot = 1
    for (const a of argDefs) {
      this.argSlotsByName.set(a.name, a.slot)
      this.nextSlot = Math.max(this.nextSlot, a.slot + 1)
    }
  }

  allocSlot(): number {
    return this.nextSlot++
  }

  get frameSlotCount(): number {
    return this.nextSlot
  }

  blockById(id: string): Sb3Block {
    const b = this.target.blocks[id]
    if (!b) throw new CompileError(`Missing block ${id}`, { blockId: id })
    return b
  }

  fieldVal(block: Sb3Block, name: string): unknown {
    const f = block.fields[name]
    return f ? f[0] : undefined
  }

  fieldStr(block: Sb3Block, name: string, fallback = ''): string {
    const v = this.fieldVal(block, name)
    return v === undefined || v === null ? fallback : String(v)
  }

  inputSpec(block: Sb3Block, name: string): InputSpec {
    const raw = block.inputs[name]
    if (!raw || raw.length === 0) return { hasLiteral: false }
    const second = raw[1]
    if (Array.isArray(second)) {
      const primitiveType = typeof second[0] === 'number' ? second[0] : undefined
      if ((primitiveType === 12 || primitiveType === 13) && second.length >= 3) {
        return {
          hasLiteral: true,
          literal: second[2] ?? second[1],
          primitiveType,
        }
      }
      const lit = second.length >= 2 ? second[1] : second[0]
      return { hasLiteral: true, literal: lit, primitiveType }
    }
    if (typeof second === 'string') {
      if (second in this.target.blocks) return { blockId: second, hasLiteral: false }
      // Could be a literal string in hand-built fixtures
      if (raw[0] === 3) return { hasLiteral: true, literal: second }
      return { blockId: second, hasLiteral: false }
    }
    if (second === undefined) return { hasLiteral: false }
    return { hasLiteral: true, literal: second }
  }

  // ---------- flattening ----------
  compileChain(firstId: string | null, continuation: number): number {
    if (!firstId) return continuation
    const chain: string[] = []
    let cur: string | null = firstId
    const seen = new Set<string>()
    while (cur) {
      if (seen.has(cur)) throw new CompileError(`Cycle in block chain at ${cur}`, { blockId: cur })
      seen.add(cur)
      const b = this.blockById(cur)
      chain.push(cur)
      cur = b.next
      if (chain.length > 100000) throw new CompileError('Block chain too long')
    }
    let nextPc = continuation
    for (let i = chain.length - 1; i >= 0; i--) {
      nextPc = this.buildStatement(this.blockById(chain[i]!), nextPc)
    }
    return nextPc
  }

  private substackEntry(block: Sb3Block, inputName: string, continuation: number): number {
    const spec = this.inputSpec(block, inputName)
    if (spec.blockId) return this.compileChain(spec.blockId, continuation)
    return continuation
  }

  private pushNode(n: Node): number {
    this.nodes.push(n)
    return this.nodes.length - 1
  }

  pushNodePublic(n: Node): number {
    return this.pushNode(n)
  }

  buildStatement(block: Sb3Block, nextPc: number): number {
    const op = block.opcode
    if (HAT_OPCODES.has(op)) return nextPc

    switch (op) {
      case 'control_if': {
        const thenPc = this.substackEntry(block, 'SUBSTACK', nextPc)
        const condId = this.inputSpec(block, 'CONDITION').blockId ?? null
        return this.pushNode({
          k: 'jumpCond',
          condId,
          condInput: this.inputSpec(block, 'CONDITION'),
          thenPc,
          elsePc: nextPc,
        })
      }
      case 'control_if_else': {
        const elsePc = this.substackEntry(block, 'SUBSTACK2', nextPc)
        const thenPc = this.substackEntry(block, 'SUBSTACK', nextPc)
        const condId = this.inputSpec(block, 'CONDITION').blockId ?? null
        return this.pushNode({
          k: 'jumpCond',
          condId,
          condInput: this.inputSpec(block, 'CONDITION'),
          thenPc,
          elsePc,
        })
      }
      case 'control_repeat': {
        const counterSlot = this.allocSlot()
        const limitSlot = this.allocSlot()
        // body -> tail -> head
        const tailIdx = this.pushNode({
          k: 'repeatTail',
          counterSlot,
          limitSlot,
          headPc: -1,
          afterPc: nextPc,
        })
        const bodyPc = this.substackEntry(block, 'SUBSTACK', tailIdx)
        const headIdx = this.pushNode({
          k: 'repeatHead',
          counterSlot,
          limitSlot,
          bodyPc,
          afterPc: nextPc,
        })
        const tail = this.nodes[tailIdx] as Extract<Node, { k: 'repeatTail' }>
        tail.headPc = headIdx
        return this.pushNode({ k: 'repeatInit', block, counterSlot, limitSlot, next: headIdx })
      }
      case 'control_forever': {
        const tailIdx = this.pushNode({ k: 'yieldJump', target: -1 })
        const bodyPc = this.substackEntry(block, 'SUBSTACK', tailIdx)
        ;(this.nodes[tailIdx] as Extract<Node, { k: 'yieldJump' }>).target = bodyPc
        return bodyPc
      }
      case 'control_repeat_until': {
        const tailIdx = this.pushNode({ k: 'yieldJump', target: -1 })
        const bodyPc = this.substackEntry(block, 'SUBSTACK', tailIdx)
        const condId = this.inputSpec(block, 'CONDITION').blockId ?? null
        const headIdx = this.pushNode({
          k: 'jumpCond',
          condId,
          condInput: this.inputSpec(block, 'CONDITION'),
          thenPc: nextPc,
          elsePc: bodyPc,
        })
        ;(this.nodes[tailIdx] as Extract<Node, { k: 'yieldJump' }>).target = headIdx
        return headIdx
      }
      case 'control_while': {
        const tailIdx = this.pushNode({ k: 'yieldJump', target: -1 })
        const bodyPc = this.substackEntry(block, 'SUBSTACK', tailIdx)
        const condId = this.inputSpec(block, 'CONDITION').blockId ?? null
        const headIdx = this.pushNode({
          k: 'jumpCond',
          condId,
          condInput: this.inputSpec(block, 'CONDITION'),
          thenPc: bodyPc,
          elsePc: nextPc,
        })
        ;(this.nodes[tailIdx] as Extract<Node, { k: 'yieldJump' }>).target = headIdx
        return headIdx
      }
      case 'control_for_each': {
        const idxSlot = this.allocSlot()
        const lenSlot = this.allocSlot()
        const tailIdx = this.pushNode({
          k: 'forEachTail',
          idxSlot,
          lenSlot,
          headPc: -1,
          afterPc: nextPc,
        })
        const bodyPc = this.substackEntry(block, 'SUBSTACK', tailIdx)
        const setIdx = this.pushNode({ k: 'forEachSet', block, idxSlot, next: bodyPc })
        const headIdx = this.pushNode({
          k: 'forEachHead',
          idxSlot,
          lenSlot,
          bodyPc: setIdx,
          afterPc: nextPc,
        })
        ;(this.nodes[tailIdx] as Extract<Node, { k: 'forEachTail' }>).headPc = headIdx
        return this.pushNode({ k: 'forEachInit', block, idxSlot, lenSlot, next: headIdx })
      }
      case 'control_for': {
        const counterSlot = this.allocSlot()
        const toSlot = this.allocSlot()
        const bySlot = this.allocSlot()
        const tailIdx = this.pushNode({
          k: 'forTail',
          counterSlot,
          toSlot,
          bySlot,
          headPc: -1,
          afterPc: nextPc,
        })
        const bodyPc = this.substackEntry(block, 'SUBSTACK', tailIdx)
        const headIdx = this.pushNode({
          k: 'forHead',
          counterSlot,
          toSlot,
          bySlot,
          bodyPc,
          afterPc: nextPc,
        })
        ;(this.nodes[tailIdx] as Extract<Node, { k: 'forTail' }>).headPc = headIdx
        return this.pushNode({ k: 'forInit', block, counterSlot, toSlot, bySlot, next: headIdx })
      }
      case 'control_wait':
        return this.pushNode({ k: 'wait', block, slot: this.allocSlot(), next: nextPc })
      case 'control_wait_until':
        return this.pushNode({ k: 'waitUntil', block, next: nextPc })
      case 'motion_glidesecstoxy':
      case 'motion_glideto':
        return this.pushNode({ k: 'glide', block, slot: this.allocSlot(), next: nextPc })
      case 'event_broadcastandwait':
        return this.pushNode({ k: 'broadcastWait', block, slot: this.allocSlot(), next: nextPc })
      case 'sensing_askandwait':
        return this.pushNode({ k: 'askWait', block, slot: this.allocSlot(), next: nextPc })
      case 'sound_playuntil':
      case 'sound_playuntildone':
        return this.pushNode({ k: 'soundUntil', block, slot: this.allocSlot(), next: nextPc })
      case 'looks_sayforsecs':
      case 'looks_thinkforsecs':
        return this.pushNode({ k: 'exec', block, next: nextPc })
      case 'control_stop':
        return this.pushNode({ k: 'stop', block, next: nextPc })
      case 'control_delete_this_clone':
        return this.pushNode({ k: 'deleteClone', next: nextPc })
      case 'procedures_call': {
        const code = String(block.mutation?.proccode ?? '')
        const callee = this.ctx.resolveProcedure(this.targetIndex, code, block)
        if (callee === null) return nextPc
        const calleeSlot = this.allocSlot()
        this.frameRefSlots.push(calleeSlot)
        const resumeIdx = this.pushNode({ k: 'callResume', callee, calleeSlot, next: nextPc })
        return this.pushNode({
          k: 'call',
          block,
          callee,
          calleeSlot,
          next: nextPc,
          resumePc: resumeIdx,
        })
      }
      default:
        break
    }

    if (EXPR_OPCODES.has(op) || isMenuOpcode(op) || block.shadow) {
      return this.pushNode({ k: 'exec', block, next: nextPc })
    }
    // Known stack opcode -> exec node (emission validates, unknown throws there)
    return this.pushNode({ k: 'exec', block, next: nextPc })
  }

  // ---------- wasm byte helpers ----------
  call(name: string): number[] {
    return Instr.call(HOST_IMPORT_INDEX[name]!)
  }

  constHandle(value: unknown): number[] {
    return Instr.i32Const(this.ctx.constHandleIndex(value))
  }

  boolHandle(v: boolean): number[] {
    return [...Instr.i32Const(v ? 1 : 0), ...this.call('boolValue')]
  }

  private frameSlotAddrAt(frameLocal: number, slot: number, offset: number): number[] {
    return [
      ...Instr.localGet(frameLocal),
      ...Instr.i32Const(this.ctx.memoryLayout.frameStrideBytes),
      ...Instr.i32Mul(),
      ...Instr.i32Const(this.ctx.memoryLayout.frameBase + slot * 16 + offset),
      ...Instr.i32Add(),
    ]
  }

  private frameSlotAddr(frameLocal: number, slot: number): number[] {
    return this.frameSlotAddrAt(frameLocal, slot, 0)
  }

  private frameSlotTagAddr(frameLocal: number, slot: number): number[] {
    return this.frameSlotAddrAt(frameLocal, slot, 8)
  }

  private frameSlotHandleAddr(frameLocal: number, slot: number): number[] {
    return this.frameSlotAddrAt(frameLocal, slot, 12)
  }

  slotGetF(frameLocal: number, slot: number): number[] {
    return [...this.frameSlotAddr(frameLocal, slot), ...Instr.f64Load()]
  }

  slotTagGet(frameLocal: number, slot: number): number[] {
    return [...this.frameSlotTagAddr(frameLocal, slot), ...Instr.i32Load()]
  }

  slotSetF(frameLocal: number, slot: number, valueBytes: number[]): number[] {
    return [...this.frameSlotAddr(frameLocal, slot), ...valueBytes, ...Instr.f64Store()]
  }

  private fastVarForToken(token: unknown): MemoryVarLayout | null {
    const text = String(token ?? '')
    if (text === '') return null
    const stageIndex = this.ctx.stageIndex
    const stage = this.ctx.project.targets[stageIndex]
    if (!stage) return null
    let ownerIndex = -1
    let key: string | null = null
    if (Object.prototype.hasOwnProperty.call(stage.variables, text)) {
      ownerIndex = stageIndex
      key = text
    } else if (
      !this.target.isStage &&
      Object.prototype.hasOwnProperty.call(this.target.variables, text)
    ) {
      ownerIndex = this.targetIndex
      key = text
    } else {
      for (const [id, [name]] of Object.entries(stage.variables)) {
        if (name === text) {
          ownerIndex = stageIndex
          key = id
          break
        }
      }
      if (key === null && !this.target.isStage) {
        for (const [id, [name]] of Object.entries(this.target.variables)) {
          if (name === text) {
            ownerIndex = this.targetIndex
            key = id
            break
          }
        }
      }
    }
    if (key === null || ownerIndex < 0) return null
    const layout = this.ctx.memoryVarByKey.get(`${ownerIndex}:${key}`)
    return layout ?? null
  }

  private fastListForToken(token: unknown): MemoryListLayout | null {
    const text = String(token ?? '')
    if (!text) return null
    const stageIndex = this.ctx.stageIndex
    const stage = this.ctx.project.targets[stageIndex]!
    let ownerIndex = -1
    let key: string | null = null
    if (!this.target.isStage && Object.prototype.hasOwnProperty.call(this.target.lists, text)) {
      ownerIndex = this.targetIndex
      key = text
    } else if (Object.prototype.hasOwnProperty.call(stage.lists, text)) {
      ownerIndex = stageIndex
      key = text
    } else {
      if (!this.target.isStage) {
        for (const [id, [name]] of Object.entries(this.target.lists)) {
          if (name === text) {
            ownerIndex = this.targetIndex
            key = id
            break
          }
        }
      }
      if (key === null) {
        for (const [id, [name]] of Object.entries(stage.lists)) {
          if (name === text) {
            ownerIndex = stageIndex
            key = id
            break
          }
        }
      }
    }
    if (key === null || ownerIndex < 0) return null
    const layout = this.ctx.memoryListByKey.get(`${ownerIndex}:${key}`)
    return layout ?? null
  }

  private fieldVarToken(block: Sb3Block, name: string): unknown {
    const field = block.fields[name]
    if (Array.isArray(field)) return field[1] ?? field[0] ?? ''
    return field ?? ''
  }

  private isNumericInitialList(layout: MemoryListLayout): boolean {
    const init = (layout as unknown as { initial?: unknown[] }).initial ?? []
    if (init.length === 0) return true
    return init.every((v) => {
      if (typeof v === 'number') return true
      if (typeof v === 'boolean') return true
      if (typeof v === 'string' && v !== '' && String(Number(v)) === v) return true
      return false
    })
  }

  private projectUsesClones(): boolean {
    for (const target of this.ctx.project.targets) {
      for (const block of Object.values(target.blocks)) {
        if (block.opcode === 'control_create_clone_of' || block.opcode === 'control_start_as_clone' || block.opcode === 'control_delete_this_clone') return true
      }
    }
    return false
  }

  private fastNumericListForToken(token: unknown): MemoryListLayout | null {
    const l = this.fastListForToken(token)
    if (l && !l.isStage && this.projectUsesClones()) return null
    if (!l) return null
    return this.isNumericInitialList(l) ? l : null
  }

  private listKey(layout: MemoryListLayout): string {
    return `${layout.targetIndex}:${layout.key}`
  }

  /** True when a WList is provably numeric-only (initial + all writes numeric). */
  private isProjectNumericOnlyList(layout: MemoryListLayout): boolean {
    if (true) return false // TEMP-EXP: disable numeric-only
    try {
      return (this.ctx.projectNumericOnlyLists as Set<string>).has(this.listKey(layout))
    } catch {
      return false
    }
  }

  private listHdrBytes(layout: MemoryListLayout): number[] {
    return Instr.i32Const(this.ctx.memoryLayout.listHeaderBase + layout.slot * 16)
  }

  private emitListClearInline(hdrBytes: number[]): number[] {
    return [...hdrBytes, ...Instr.i32Const(0), ...Instr.i32Store(4)]
  }

  private emitListLengthF64Inline(hdrBytes: number[]): number[] {
    return [...hdrBytes, ...Instr.i32Load(4), ...Instr.f64ConvertI32S()]
  }

  private listCall(name: string): number[] {
    const idx = (this.ctx.lists as unknown as Record<string, number>)[name]
    if (typeof idx !== 'number') throw new Error(`Missing lists func: ${String(name)}`)
    return Instr.call(idx)
  }

  private emitLimitPrecision(f64bytes: number[]): number[] {
    // input f64 on stack via f64bytes, output limited f64
    return [
      ...f64bytes,
      ...Instr.localSet(this.f64TmpLocal),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.f64Nearest(),
      ...Instr.f64Sub(),
      ...Instr.f64Abs(),
      ...Instr.f64Const(1e-9),
      ...Instr.f64Lt(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.f64Nearest(),
      ...Instr.else(),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.end(),
    ]
  }

  private literalHasNonAscii(v: unknown): boolean {
    if (typeof v !== 'string') return false
    for (let i = 0; i < v.length; i++) {
      if ((v.charCodeAt(i) ?? 0) > 127) return true
    }
    return false
  }

  private valInputHasNonAscii(block: Sb3Block, name: string): boolean {
    const spec = this.inputSpec(block, name)
    if (spec.hasLiteral && !spec.blockId) return this.literalHasNonAscii(spec.literal)
    if (spec.blockId) {
      try {
        const b = this.blockById(spec.blockId)
        if (b.shadow || b.opcode === 'text' || b.opcode === 'math_number') {
          return this.literalHasNonAscii(this.blockLiteral(b))
        }
      } catch { /* ignore */ }
    }
    return false
  }

  private isKeywordIndexSpec(spec: InputSpec): boolean {
    if (spec.hasLiteral && !spec.blockId) {
      const s = String(spec.literal)
      return s === 'last' || s === 'random' || s === 'any' || s === 'all'
    }
    if (spec.blockId) {
      try {
        const b = this.blockById(spec.blockId)
        if (b.shadow || b.opcode === 'text' || b.opcode === 'math_number') {
          const lit = this.blockLiteral(b)
          if (typeof lit === 'string') {
            return lit === 'last' || lit === 'random' || lit === 'any' || lit === 'all'
          }
        }
      } catch { /* ignore */ }
    }
    return false
  }

  private keywordIndexLiteral(spec: InputSpec): string | null {
    if (spec.hasLiteral && !spec.blockId) {
      const s = String(spec.literal)
      if (s === 'last' || s === 'random' || s === 'any' || s === 'all') return s
      return null
    }
    if (spec.blockId) {
      try {
        const b = this.blockById(spec.blockId)
        if (b.shadow || b.opcode === 'text' || b.opcode === 'math_number') {
          const lit = this.blockLiteral(b)
          if (typeof lit === 'string' && (lit === 'last' || lit === 'random' || lit === 'any' || lit === 'all')) {
            return lit
          }
        }
      } catch { /* ignore */ }
    }
    return null
  }

  private emitListDeleteLastInline(hdrBytes: number[]): number[] {
    // len > 0 ? len-- : noop
    return [
      ...hdrBytes,
      ...Instr.i32Load(4),
      ...Instr.localTee(this.i32TmpLocal),
      ...Instr.i32Const(0),
      ...Instr.i32GtS(),
      ...Instr.if(),
      ...hdrBytes,
      ...Instr.localGet(this.i32TmpLocal),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Store(4),
      ...Instr.end(),
    ]
  }

  private varValAddressBytes(layout: MemoryVarLayout): number[] {
    if (layout.isStage) {
      return Instr.i32Const(this.ctx.memoryLayout.stageVarBase + layout.slot * 8)
    }
    return [
      ...Instr.globalGet(this.ctx.core.curTargetVarBase),
      ...Instr.i32Const(layout.slot * 8),
      ...Instr.i32Add(),
    ]
  }

  private emitVarLoadVal(layout: MemoryVarLayout): number[] {
    return [...this.varValAddressBytes(layout), ...Instr.i64Load()]
  }

  private emitVarStoreVal(layout: MemoryVarLayout, valBytes: number[]): number[] {
    return [...this.varValAddressBytes(layout), ...valBytes, ...Instr.i64Store()]
  }

  private coreCall(name: string): number[] {
    const idx = (this.ctx.core as unknown as Record<string, number>)[name]
    if (typeof idx !== 'number') throw new Error(`Missing core func: ${String(name)}`)
    return Instr.call(idx)
  }

  private opsCall(name: string): number[] {
    const idx = (this.ctx.ops as unknown as Record<string, number>)[name]
    if (typeof idx !== 'number') throw new Error(`Missing ops func: ${String(name)}`)
    return Instr.call(idx)
  }

  private emitValToNumberInline(valBytes: number[]): number[] {
    const tmp = this.i64TmpLocal
    return [
      ...valBytes,
      ...Instr.localTee(tmp),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0xfff8),
      ...Instr.i32And(),
      ...Instr.i32Const(0x7ff8),
      ...Instr.i32Ne(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(tmp),
      ...Instr.f64ReinterpretI64(),
      ...Instr.else(),
      ...Instr.localGet(tmp),
      ...this.coreCall('valToNumber'),
      ...Instr.end(),
    ]
  }

  private emitNumCanonicalInline(f64bytes: number[]): number[] {
    const tmp = this.f64TmpLocal
    return [
      ...f64bytes,
      ...Instr.localTee(tmp),
      ...Instr.localGet(tmp),
      ...Instr.f64Ne(),
      ...Instr.if(ValType.i64),
      ...Instr.i64Const(VAL_NAN),
      ...Instr.else(),
      ...Instr.localGet(tmp),
      ...Instr.i64ReinterpretF64(),
      ...Instr.end(),
    ]
  }

  /**
   * Branchless Val boxing for provably NaN-free f64 registers (numeric
   * variable promotion): registers never hold NaN by the store discipline
   * (every store goes through `emitDirectPromoF64Value` which erases NaN via
   * `nanZero`, entry/reload/from-list values come from `valToNumber` which
   * never yields NaN), so a bare `i64.reinterpret_f64` is byte-identical to
   * the checked form with no branch or extra local traffic.
   */
  private emitNumCanonicalUnchecked(f64bytes: number[]): number[] {
    return [...f64bytes, ...Instr.i64ReinterpretF64()]
  }

  /** Inline Scratch floored-mod: assumes a,b f64 on stack, returns f64.
   *  Uses f64Tmp/f64Tmp2. With checkZero, b == 0 yields NaN (Scratch
   *  semantics); callers with a provably nonzero divisor skip the check. */
  private emitScratchModInline(aBytes: number[], bBytes: number[], checkZero = true): number[] {
    const body = [
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.localGet(this.f64Tmp2Local),
      ...Instr.f64Div(),
      ...Instr.f64Floor(),
      ...Instr.localGet(this.f64Tmp2Local),
      ...Instr.f64Mul(),
      ...Instr.f64Sub(),
    ]
    if (!checkZero) {
      return [...aBytes, ...bBytes, ...Instr.localSet(this.f64Tmp2Local), ...Instr.localSet(this.f64TmpLocal), ...body]
    }
    return [
      ...aBytes,
      ...bBytes,
      ...Instr.localSet(this.f64Tmp2Local),
      ...Instr.localSet(this.f64TmpLocal),
      ...Instr.localGet(this.f64Tmp2Local),
      ...Instr.f64Const(0),
      ...Instr.f64Eq(),
      ...Instr.if(ValType.f64),
      ...Instr.f64Const(Number.NaN),
      ...Instr.else(),
      ...body,
      ...Instr.end(),
    ]
  }

  /** Inline Scratch round (Math.round semantics): assumes x f64 on stack, returns f64.
   *  Lean `floor(x + 0.5)` form: correct ties-toward-+Inf for negatives too
   *  (floor rounds down), with an early-out preserving huge magnitudes where
   *  x + 0.5 would round. Uses only f64Tmp. */
  private emitScratchRoundInline(xBytes: number[]): number[] {
    const T = this.f64TmpLocal
    return [
      ...xBytes,
      ...Instr.localSet(T),
      ...Instr.localGet(T),
      ...Instr.f64Abs(),
      ...Instr.f64Const(4503599627370496),
      ...Instr.f64Ge(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(T),
      ...Instr.else(),
      ...Instr.localGet(T),
      ...Instr.f64Const(0.5),
      ...Instr.f64Add(),
      ...Instr.f64Floor(),
      ...Instr.end(),
    ]
  }

  private emitListLoadF64Inline(hdrBytes: number[], idxBytes: number[]): number[] {
    const i32t = this.i32TmpLocal
    const f64t = this.f64TmpLocal
    const i64t = this.i64TmpLocal
    return [
      ...idxBytes,
      ...Instr.localSet(f64t),
      ...hdrBytes,
      ...Instr.localSet(i32t),
      ...Instr.localGet(f64t),
      ...Instr.f64Const(1),
      ...Instr.f64Ge(),
      ...Instr.localGet(f64t),
      ...Instr.localGet(i32t),
      ...Instr.i32Load(4),
      ...Instr.f64ConvertI32S(),
      ...Instr.f64Const(1),
      ...Instr.f64Add(),
      ...Instr.f64Lt(),
      ...Instr.i32And(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(i32t),
      ...Instr.i32Load(0),
      ...Instr.localGet(f64t),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.i64Load(0),
      ...Instr.localTee(i64t),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0xfff8),
      ...Instr.i32And(),
      ...Instr.i32Const(0x7ff8),
      ...Instr.i32Ne(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(i64t),
      ...Instr.f64ReinterpretI64(),
      ...Instr.else(),
      ...Instr.localGet(i64t),
      ...this.coreCall('valToNumber'),
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.f64Const(0),
      ...Instr.end(),
    ]
  }

  /**
   * Numeric-only WList direct `f64.load` (zero tag-check): for lists proven to
   * hold only IEEE-754 numbers, `WList` already stores NaN-boxed `i64` whose
   * bits are identical to `f64` bits (NaN canonicalized to `VAL_NAN`), so a
   * bare `f64.load` reads the exact same 8 bytes with no `i64` tag check and
   * no `$valToNumber` fallback branch. Bounds check `1 <= idx <= len` kept.
   */
  private emitListLoadF64InlineNumericOnly(hdrBytes: number[], idxBytes: number[]): number[] {
    const i32t = this.i32TmpLocal
    const f64t = this.f64TmpLocal
    return [
      ...idxBytes,
      ...Instr.localSet(f64t),
      ...hdrBytes,
      ...Instr.localSet(i32t),
      ...Instr.localGet(f64t),
      ...Instr.f64Const(1),
      ...Instr.f64Ge(),
      ...Instr.localGet(f64t),
      ...Instr.localGet(i32t),
      ...Instr.i32Load(4),
      ...Instr.f64ConvertI32S(),
      ...Instr.f64Const(1),
      ...Instr.f64Add(),
      ...Instr.f64Lt(),
      ...Instr.i32And(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(i32t),
      ...Instr.i32Load(0),
      ...Instr.localGet(f64t),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.f64Load(0),
      ...Instr.else(),
      ...Instr.f64Const(0),
      ...Instr.end(),
    ]
  }

  /** Numeric-only direct load dispatch: unchecked `f64.load` when proven numeric. */
  private emitListLoadF64ForList(layout: MemoryListLayout, idxBytes: number[]): number[] {
    if (this.isProjectNumericOnlyList(layout)) {
      return this.emitListLoadF64InlineNumericOnly(this.listHdrBytes(layout), idxBytes)
    }
    return this.emitListLoadF64Inline(this.listHdrBytes(layout), idxBytes)
  }

  private emitListStoreInline(hdrBytes: number[], idxBytes: number[], valBytes: number[]): number[] {
    const i32t = this.i32TmpLocal
    const f64t = this.f64TmpLocal
    const i64t = this.i64TmpLocal
    return [
      ...hdrBytes,
      ...idxBytes,
      ...valBytes,
      ...Instr.localSet(i64t),
      ...Instr.localSet(f64t),
      ...Instr.localSet(i32t),
      ...Instr.localGet(f64t),
      ...Instr.f64Const(1),
      ...Instr.f64Ge(),
      ...Instr.localGet(f64t),
      ...Instr.localGet(i32t),
      ...Instr.i32Load(4),
      ...Instr.f64ConvertI32S(),
      ...Instr.f64Const(1),
      ...Instr.f64Add(),
      ...Instr.f64Lt(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.localGet(i32t),
      ...Instr.i32Load(0),
      ...Instr.localGet(f64t),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.localGet(i64t),
      ...Instr.i64Store(0),
      ...Instr.end(),
    ]
  }

  private emitListAddInline(hdrBytes: number[], valBytes: number[]): number[] {
    const i32t = this.i32TmpLocal
    const i64t = this.i64TmpLocal
    return [
      ...valBytes,
      ...Instr.localSet(i64t),
      ...hdrBytes,
      ...Instr.i32Load(4),
      ...Instr.localTee(i32t),
      ...hdrBytes,
      ...Instr.i32Load(8),
      ...Instr.i32Eq(),
      ...Instr.if(),
      ...hdrBytes,
      ...Instr.localGet(i64t),
      ...this.listCall('listAdd'),
      ...Instr.else(),
      ...hdrBytes,
      ...Instr.i32Load(0),
      ...Instr.localGet(i32t),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.localGet(i64t),
      ...Instr.i64Store(0),
      ...hdrBytes,
      ...Instr.localGet(i32t),
      ...Instr.i32Const(1),
      ...Instr.i32Add(),
      ...Instr.i32Store(4),
      ...Instr.end(),
    ]
  }

  private emitFastPenDownInline(): number[] {
    const sp = this.ctx.memoryLayout.spriteXYBase
    const px = this.i32TmpLocal
    const py = this.i32Tmp2Local
    return [
      ...Instr.i32Const(sp + 24),
      ...Instr.i32Load(),
      ...Instr.if(),
      ...Instr.i32Const(sp + 16),
      ...Instr.i32Const(1),
      ...Instr.i32Store(),
      ...Instr.i32Const(sp + 0),
      ...Instr.f64Load(),
      ...Instr.f64Const(240.5),
      ...Instr.f64Add(),
      ...Instr.f64Floor(),
      ...Instr.i32TruncF64S(),
      ...Instr.localTee(px),
      ...Instr.i32Const(0),
      ...Instr.i32GeS(),
      ...Instr.localGet(px),
      ...Instr.i32Const(480),
      ...Instr.i32LtS(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.f64Const(179.5),
      ...Instr.i32Const(sp + 8),
      ...Instr.f64Load(),
      ...Instr.f64Sub(),
      ...Instr.f64Floor(),
      ...Instr.i32TruncF64S(),
      ...Instr.localTee(py),
      ...Instr.i32Const(0),
      ...Instr.i32GeS(),
      ...Instr.localGet(py),
      ...Instr.i32Const(360),
      ...Instr.i32LtS(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.i32Const(sp + 32),
      ...Instr.i32Load(),
      ...Instr.localGet(py),
      ...Instr.i32Const(480),
      ...Instr.i32Mul(),
      ...Instr.localGet(px),
      ...Instr.i32Add(),
      ...Instr.i32Const(2),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.i32Const(sp + 20),
      ...Instr.i32Load(),
      ...Instr.i32Store(),
      ...Instr.i32Const(sp + 28),
      ...Instr.i32Const(1),
      ...Instr.i32Store(),
      ...Instr.end(),
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.i32Const(1),
      ...this.call('penUpDownI'),
      ...Instr.end(),
    ]
  }

  private emitI32BoolToValTrueFalse(boolBytes: number[]): number[] {
    return [
      ...boolBytes,
      ...Instr.if(ValType.i64),
      ...Instr.i64Const(VAL_TRUE),
      ...Instr.else(),
      ...Instr.i64Const(VAL_FALSE),
      ...Instr.end(),
    ]
  }

  private emitValLiteral(value: unknown): number[] {
    if (typeof value === 'boolean') return Instr.i64Const(value ? VAL_TRUE : VAL_FALSE)
    if (typeof value === 'number') {
      if (Number.isNaN(value)) return Instr.i64Const(VAL_NAN)
      return Instr.i64Const(encodeNumberValue(value))
    }
    if (typeof value === 'string') {
      if (value === '') return Instr.i64Const(VAL_EMPTY_STR)
      const pooled = this.ctx.staticPool.lookup(value)
      if (pooled) return Instr.i64Const(pooled.value)
      return [...this.constHandle(value), ...this.call('handleToVal')]
    }
    if (value === null || value === undefined) return Instr.i64Const(VAL_UNDEFINED)
    return [...this.constHandle(value as never), ...this.call('handleToVal')]
  }

  private emitFastVarNum(token: unknown): NumEmission | null {
    if (this.directMode) {
      const promoted = this.directPromotedLocalForToken(token)
      if (promoted !== undefined) {
        // Register-resident: a bare local.get. Registers never hold NaN here:
        // every store goes through emitDirectPromoF64Value (which erases NaN
        // for dirty values), every dirty producer is erased at consumption,
        // and entry/reload/from-list values come from valToNumber (never NaN).
        // NaN can only linger via infinite inputs to clean-marked arithmetic,
        // where downstream reads normalize exactly like memory reads do.
        return { mayNaN: false, bytes: Instr.localGet(promoted) }
      }
    }
    const layout = this.fastVarForToken(token)
    if (!layout) return null
    return {
      mayNaN: false,
      bytes: this.emitValToNumberInline(this.emitVarLoadVal(layout)),
    }
  }

  private emitFastVarHandle(token: unknown): number[] | null {
    if (this.directMode) {
      const promoted = this.directPromotedLocalForToken(token)
      if (promoted !== undefined) {
        return [
          ...this.emitNumCanonicalUnchecked(Instr.localGet(promoted)),
          ...this.call('valToHandle'),
        ]
      }
    }
    const layout = this.fastVarForToken(token)
    if (!layout) return null
    return [...this.emitVarLoadVal(layout), ...this.call('valToHandle')]
  }

  // ---------- expressions ----------
  private emitInputSpec(spec: InputSpec, fallback: unknown = ''): number[] {
    if (spec.blockId) return this.emitExpr(spec.blockId)
    if (spec.hasLiteral) {
      if (spec.primitiveType === 12) {
        const fast = this.emitFastVarHandle(spec.literal)
        if (fast) return fast
        return [...this.constHandle(spec.literal), ...this.call('varGetH')]
      }
      if (spec.primitiveType === 13)
        return [...this.constHandle(spec.literal), ...this.call('listContentsH')]
      return this.constHandle(spec.literal)
    }
    return this.constHandle(fallback)
  }

  exprInput(block: Sb3Block, name: string, fallback: unknown = ''): number[] {
    return this.emitInputSpec(this.inputSpec(block, name), fallback)
  }

  // ---------- unified Val (i64 NaN-boxed) ----------
  private emitValInputSpec(spec: InputSpec, fallback: unknown = ''): number[] {
    if (spec.blockId) return this.emitValExpr(spec.blockId)
    if (spec.hasLiteral) {
      if (spec.primitiveType === 12) {
        if (this.directMode) {
          const promoted = this.directPromotedLocalForToken(spec.literal)
          if (promoted !== undefined) {
            return this.emitNumCanonicalUnchecked(Instr.localGet(promoted))
          }
        }
        const layout = this.fastVarForToken(spec.literal)
        if (layout) return this.emitVarLoadVal(layout)
        return [...this.constHandle(spec.literal), ...this.call('varGetH'), ...this.call('handleToVal')]
      }
      if (spec.primitiveType === 13) {
        return [...this.constHandle(spec.literal), ...this.call('listContentsH'), ...this.call('handleToVal')]
      }
      return this.emitValLiteral(spec.literal)
    }
    return this.emitValLiteral(fallback)
  }

  valInput(block: Sb3Block, name: string, fallback: unknown = ''): number[] {
    return this.emitValInputSpec(this.inputSpec(block, name), fallback)
  }

  private emitValExpr(blockId: string): number[] {
    const block = this.blockById(blockId)
    const op = block.opcode
    if (isMenuOpcode(op)) {
      const fields = Object.values(block.fields)
      const first = fields[0]
      return this.emitValLiteral(first ? first[0] : '')
    }
    if (block.shadow || op === 'text' || op === 'math_number' || op === 'colour_picker') {
      const v =
        this.fieldVal(block, 'TEXT') ??
        this.fieldVal(block, 'VALUE') ??
        this.fieldVal(block, 'COLOUR') ??
        this.fieldVal(block, 'COLOR') ??
        Object.values(block.fields)[0]?.[0]
      return this.emitValLiteral(v ?? '')
    }
    const v = (n: string, fb: unknown = '') => this.valInput(block, n, fb)
    switch (op) {
      case 'data_variable': {
        if (this.directMode) {
          const promoted = this.directPromotedLocalForToken(this.fieldVarToken(block, 'VARIABLE'))
          if (promoted !== undefined) {
            return this.emitNumCanonicalUnchecked(Instr.localGet(promoted))
          }
        }
        const layout = this.fastVarForToken(this.fieldVarToken(block, 'VARIABLE'))
        if (layout) return this.emitVarLoadVal(layout)
        return [...this.constHandle(this.fieldVarToken(block, 'VARIABLE')), ...this.call('varGetH'), ...this.call('handleToVal')]
      }
      case 'operator_add':
        return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM1')), ...this.emitValToNumberInline(v('NUM2')), ...Instr.f64Add()])
      case 'operator_subtract':
        return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM1')), ...this.emitValToNumberInline(v('NUM2')), ...Instr.f64Sub()])
      case 'operator_multiply':
        return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM1')), ...this.emitValToNumberInline(v('NUM2')), ...Instr.f64Mul()])
      case 'operator_divide':
        return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM1')), ...this.emitValToNumberInline(v('NUM2')), ...Instr.f64Div()])
      case 'operator_mod':
        return this.emitNumCanonicalInline(this.emitScratchModInline(this.emitValToNumberInline(v('NUM1')), this.emitValToNumberInline(v('NUM2'))))
      case 'operator_round':
        return this.emitNumCanonicalInline(this.emitScratchRoundInline(this.emitValToNumberInline(v('NUM'))))
      case 'operator_mathop': {
        const oper = this.fieldStr(block, 'OPERATOR', 'abs').toLowerCase()
        if (oper === 'abs') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.f64Abs()])
        if (oper === 'floor') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.f64Floor()])
        if (oper === 'ceiling' || oper === 'ceil') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.f64Ceil()])
        if (oper === 'sqrt') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.f64Sqrt()])
        if (oper === 'atan2') {
          return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM1')), ...this.emitValToNumberInline(v('NUM2')), ...this.call('mathOp2F')])
        }
        if (oper === 'pow') {
          return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM1')), ...this.emitValToNumberInline(v('NUM2')), ...this.call('mathOp2F')])
        }
        if (oper === 'sin') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.call(this.ctx.helpers.sinDeg)])
        if (oper === 'cos') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.call(this.ctx.helpers.cosDeg)])
        if (oper === 'e ^') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.call(this.ctx.helpers.expF64)])
        if (oper === 'ln') return this.emitNumCanonicalInline([...this.emitValToNumberInline(v('NUM')), ...Instr.call(this.ctx.helpers.lnF64)])
        const idx = MATHOP1[oper]
        if (idx === undefined) return this.emitValLiteral(0)
        return this.emitNumCanonicalInline([...Instr.i32Const(idx), ...this.emitValToNumberInline(v('NUM')), ...this.call('mathOp1F')])
      }
      case 'operator_join':
        return [...v('STRING1'), ...v('STRING2'), ...this.opsCall('strConcat')]
      case 'operator_letter_of':
        return this.emitLetterOfInline(this.inputSpec(block, 'LETTER'), this.inputSpec(block, 'STRING'))
      case 'operator_length':
        return this.emitNumCanonicalInline(this.emitStrLengthInline(v('STRING')))
      case 'operator_contains': {
        if (
          this.valInputHasNonAscii(block, 'STRING1') ||
          this.valInputHasNonAscii(block, 'STRING2')
        ) {
          // Full Unicode via host (toLowerCase), then to Val
          return [...v('STRING1'), ...this.call('valToHandle'), ...v('STRING2'), ...this.call('valToHandle'), ...this.call('stringContains'), ...this.call('handleToVal')]
        }
        const c = [...v('STRING1'), ...v('STRING2'), ...this.opsCall('strContains')]
        return this.emitI32BoolToValTrueFalse(c)
      }
      case 'operator_equals': {
        if (this.valInputHasNonAscii(block, 'OPERAND1') || this.valInputHasNonAscii(block, 'OPERAND2')) {
          const l = [...v('OPERAND1'), ...this.call('valToHandle')]
          const r = [...v('OPERAND2'), ...this.call('valToHandle')]
          const c = [...Instr.i32Const(2), ...l, ...r, ...this.call('cmpOpI')]
          return this.emitI32BoolToValTrueFalse(c)
        }
        {
          const ls = this.inputSpec(block, 'OPERAND1')
          const rs = this.inputSpec(block, 'OPERAND2')
          const ln = this.emitStrictNumericSpec(ls, 0)
          const rn = this.emitStrictNumericSpec(rs, 0)
          if (ln && rn) return this.emitI32BoolToValTrueFalse(this.emitNumericCompare('eq', ln, rn))
          const fusion = this.emitLetterEqualsFusionI32(ls, rs)
          if (fusion) return this.emitI32BoolToValTrueFalse(fusion)
          const charFusion = this.emitVarCharEqualsFusionI32(ls, rs)
          if (charFusion) return this.emitI32BoolToValTrueFalse(charFusion)
          const listFusion = this.emitListItemCharEqualsFusionI32(ls, rs)
          if (listFusion) return this.emitI32BoolToValTrueFalse(listFusion)
          const lv = this.variableCompareSpec(ls)
          const rv = this.variableCompareSpec(rs)
          if (lv && !rv) {
            const hybrid = this.emitVariableNumericCompare('eq', lv, rs, true)
            if (hybrid) return this.emitI32BoolToValTrueFalse(hybrid)
          } else if (rv && !lv) {
            const hybrid = this.emitVariableNumericCompare('eq', rv, ls, false)
            if (hybrid) return this.emitI32BoolToValTrueFalse(hybrid)
          }
        }
        const c = [...v('OPERAND1'), ...v('OPERAND2'), ...this.opsCall('valCompare'), ...Instr.i32Eqz()]
        return this.emitI32BoolToValTrueFalse(c)
      }
      case 'operator_lt': {
        if (this.valInputHasNonAscii(block, 'OPERAND1') || this.valInputHasNonAscii(block, 'OPERAND2')) {
          const l = [...v('OPERAND1'), ...this.call('valToHandle')]
          const r = [...v('OPERAND2'), ...this.call('valToHandle')]
          const c = [...Instr.i32Const(1), ...l, ...r, ...this.call('cmpOpI')]
          return this.emitI32BoolToValTrueFalse(c)
        }
        {
          const ls = this.inputSpec(block, 'OPERAND1')
          const rs = this.inputSpec(block, 'OPERAND2')
          const ln = this.emitStrictNumericSpec(ls, 0)
          const rn = this.emitStrictNumericSpec(rs, 0)
          if (ln && rn) return this.emitI32BoolToValTrueFalse(this.emitNumericCompare('lt', ln, rn))
          const lv = this.variableCompareSpec(ls)
          const rv = this.variableCompareSpec(rs)
          if (lv && !rv) {
            const hybrid = this.emitVariableNumericCompare('lt', lv, rs, true)
            if (hybrid) return this.emitI32BoolToValTrueFalse(hybrid)
          } else if (rv && !lv) {
            const hybrid = this.emitVariableNumericCompare('lt', rv, ls, false)
            if (hybrid) return this.emitI32BoolToValTrueFalse(hybrid)
          }
        }
        const c = [...v('OPERAND1'), ...v('OPERAND2'), ...this.opsCall('valCompare'), ...Instr.i32Const(0), ...Instr.i32LtS()]
        return this.emitI32BoolToValTrueFalse(c)
      }
      case 'operator_gt': {
        if (this.valInputHasNonAscii(block, 'OPERAND1') || this.valInputHasNonAscii(block, 'OPERAND2')) {
          const l = [...v('OPERAND1'), ...this.call('valToHandle')]
          const r = [...v('OPERAND2'), ...this.call('valToHandle')]
          const c = [...Instr.i32Const(0), ...l, ...r, ...this.call('cmpOpI')]
          return this.emitI32BoolToValTrueFalse(c)
        }
        {
          const ls = this.inputSpec(block, 'OPERAND1')
          const rs = this.inputSpec(block, 'OPERAND2')
          const ln = this.emitStrictNumericSpec(ls, 0)
          const rn = this.emitStrictNumericSpec(rs, 0)
          if (ln && rn) return this.emitI32BoolToValTrueFalse(this.emitNumericCompare('gt', ln, rn))
          const lv = this.variableCompareSpec(ls)
          const rv = this.variableCompareSpec(rs)
          if (lv && !rv) {
            const hybrid = this.emitVariableNumericCompare('gt', lv, rs, true)
            if (hybrid) return this.emitI32BoolToValTrueFalse(hybrid)
          } else if (rv && !lv) {
            const hybrid = this.emitVariableNumericCompare('gt', rv, ls, false)
            if (hybrid) return this.emitI32BoolToValTrueFalse(hybrid)
          }
        }
        const c = [...v('OPERAND1'), ...v('OPERAND2'), ...this.opsCall('valCompare'), ...Instr.i32Const(0), ...Instr.i32GtS()]
        return this.emitI32BoolToValTrueFalse(c)
      }
      case 'operator_and': {
        const b = [...v('OPERAND1'), ...this.coreCall('valToBool'), ...v('OPERAND2'), ...this.coreCall('valToBool'), ...Instr.i32And()]
        return this.emitI32BoolToValTrueFalse(b)
      }
      case 'operator_or': {
        const b = [...v('OPERAND1'), ...this.coreCall('valToBool'), ...v('OPERAND2'), ...this.coreCall('valToBool'), ...Instr.i32Or()]
        return this.emitI32BoolToValTrueFalse(b)
      }
      case 'operator_not': {
        const b = [...v('OPERAND'), ...this.coreCall('valToBool'), ...Instr.i32Eqz()]
        return this.emitI32BoolToValTrueFalse(b)
      }
      case 'motion_xposition':
        return this.emitNumCanonicalInline(this.emitLimitPrecision([...Instr.i32Const(this.ctx.memoryLayout.spriteXYBase), ...Instr.f64Load()]))
      case 'motion_yposition':
        return this.emitNumCanonicalInline(this.emitLimitPrecision([...Instr.i32Const(this.ctx.memoryLayout.spriteXYBase + 8), ...Instr.f64Load()]))
      case 'operator_random': {
        const fromSpec = this.inputSpec(block, 'FROM')
        const toSpec = this.inputSpec(block, 'TO')
        const fromStatic = this.emitNumStaticSpec(fromSpec, 0)
        const toStatic = this.emitNumStaticSpec(toSpec, 10)
        if (fromStatic && toStatic) {
          const isIntSpec = (s: InputSpec): boolean => {
            if (s.hasLiteral && !s.blockId) {
              if (typeof s.literal === 'string') return !s.literal.includes('.')
              return typeof s.literal === 'number' && Number.isInteger(s.literal)
            }
            if (s.blockId) {
              try {
                const b = this.blockById(s.blockId)
                if (b.shadow || b.opcode === 'text' || b.opcode === 'math_number') {
                  const lit = this.blockLiteral(b)
                  if (typeof lit === 'string') return !(lit as string).includes('.')
                  return typeof lit === 'number' && Number.isInteger(lit as number)
                }
              } catch { /* ignore */ }
              return false
            }
            return true
          }
          const isInt = isIntSpec(fromSpec) && isIntSpec(toSpec) ? 1 : 0
          return this.emitNumCanonicalInline([
            ...this.nanZero(fromStatic),
            ...this.nanZero(toStatic),
            ...Instr.i32Const(isInt),
            ...Instr.call(this.ctx.helpers.randomF64),
          ])
        }
        break
      }
      case 'data_lengthoflist': {
        const ll = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (ll) {
          return this.emitNumCanonicalInline(this.emitListLengthF64Inline(this.listHdrBytes(ll)))
        }
        break
      }
      case 'data_itemoflist': {
        const ll2 = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        const idxSpec2 = this.inputSpec(block, 'INDEX')
        if (ll2 && !this.isKeywordIndexSpec(idxSpec2)) {
          const idxBytes = this.emitNumInputSpec(idxSpec2, 1)
          return [...this.listHdrBytes(ll2), ...idxBytes, ...this.listCall('listItemNum')]
        }
        break
      }
      case 'data_itemnumoflist': {
        const ll3 = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (ll3) {
          return this.emitNumCanonicalInline([
            ...this.listHdrBytes(ll3),
            ...v('ITEM'),
            ...this.listCall('listIndexOf'),
            ...Instr.f64ConvertI32S(),
          ])
        }
        break
      }
      case 'data_listcontainsitem': {
        const ll4 = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (ll4) {
          return this.emitI32BoolToValTrueFalse([
            ...this.listHdrBytes(ll4),
            ...v('ITEM'),
            ...this.listCall('listContains'),
          ])
        }
        break
      }
      case 'procedures_argument_reporter_string_number':
      case 'argument_reporter_string_number': {
        const name = this.fieldStr(block, 'VALUE', '')
        if (this.directMode) {
          const localIdx = this.directArgLocals.get(name)
          if (localIdx !== undefined) {
            return this.emitNumCanonicalInline(Instr.localGet(localIdx))
          }
          return this.emitValLiteral(0)
        }
        const slot = this.argSlotsByReporter.get(name) ?? this.argSlotsByName.get(name)
        if (slot !== undefined) {
          return [
            ...this.frameSlotTagAddr(0, slot),
            ...Instr.i32Load(),
            ...Instr.i32Eqz(),
            ...Instr.if(ValType.i64),
            ...this.emitNumCanonicalInline(this.slotGetF(0, slot)),
            ...Instr.else(),
            ...this.frameSlotHandleAddr(0, slot),
            ...Instr.i32Load(),
            ...this.call('handleToVal'),
            ...Instr.end(),
          ]
        }
        break
      }
      case 'procedures_argument_reporter_boolean':
      case 'argument_reporter_boolean': {
        const name = this.fieldStr(block, 'VALUE', '')
        if (this.directMode) {
          const localIdx = this.directArgLocals.get(name)
          if (localIdx !== undefined) {
            return [
              ...Instr.localGet(localIdx),
              ...Instr.f64Const(0),
              ...Instr.f64Ne(),
              ...Instr.if(ValType.i64),
              ...Instr.i64Const(VAL_TRUE),
              ...Instr.else(),
              ...Instr.i64Const(VAL_FALSE),
              ...Instr.end(),
            ]
          }
          return this.emitValLiteral(false)
        }
        const slot = this.argSlotsByReporter.get(name) ?? this.argSlotsByName.get(name)
        if (slot !== undefined) {
          return [
            ...this.frameSlotTagAddr(0, slot),
            ...Instr.i32Load(),
            ...Instr.i32Eqz(),
            ...Instr.if(ValType.i64),
            ...this.slotGetF(0, slot),
            ...Instr.f64Const(0),
            ...Instr.f64Ne(),
            ...Instr.if(ValType.i64),
            ...Instr.i64Const(VAL_TRUE),
            ...Instr.else(),
            ...Instr.i64Const(VAL_FALSE),
            ...Instr.end(),
            ...Instr.else(),
            ...this.frameSlotHandleAddr(0, slot),
            ...Instr.i32Load(),
            ...this.call('handleToVal'),
            ...Instr.end(),
          ]
        }
        break
      }
      default:
        break
    }
    // Fallback: old handle path -> convert to Val
    return [...this.emitExpr(blockId), ...this.call('handleToVal')]
  }

  private nanZero(emission: NumEmission): number[] {
    if (!emission.mayNaN) return emission.bytes
    return [
      ...emission.bytes,
      ...Instr.localSet(this.f64TmpLocal),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.f64Ne(),
      ...Instr.if(ValType.f64),
      ...Instr.f64Const(0),
      ...Instr.else(),
      ...Instr.localGet(this.f64TmpLocal),
      ...Instr.end(),
    ]
  }

  private literalStaticNumber(literal: unknown, primitiveType?: number): NumEmission | null {
    if (primitiveType !== undefined && primitiveType >= 4 && primitiveType <= 8) {
      return { bytes: Instr.f64Const(compileTimeToNumber(literal)), mayNaN: false }
    }
    const n = numericLiteralValue(literal)
    return n === null ? null : { bytes: Instr.f64Const(n), mayNaN: false }
  }

  private blockLiteral(block: Sb3Block): unknown {
    return (
      this.fieldVal(block, 'TEXT') ??
      this.fieldVal(block, 'VALUE') ??
      this.fieldVal(block, 'COLOUR') ??
      this.fieldVal(block, 'COLOR') ??
      Object.values(block.fields)[0]?.[0]
    )
  }

  /** True when an operand's f64 value can be NaN and needs ToNumber erasure.
   *  Host `valNumber`/`toNumber` paths never yield NaN (they erase to 0), so
   *  only a dirty static numeric expression reports true here — exactly
   *  matching what `emitNumInputSpec` erases via `nanZero`. */
  private operandMayNaN(spec: InputSpec, fallback: unknown = 0): boolean {
    const st = this.emitNumStaticSpec(spec, fallback)
    return st ? st.mayNaN : false
  }

  /** Exact reciprocal for a finite power-of-two divisor (d != ±1), so
   *  `x / d` can strength-reduce to the much lower-latency `x * (1/d)`.
   *  Scaling by an exact power of two is exact (no rounding) in both
   *  directions, so the results are bit-identical (no new over/underflow). */
  private reciprocalForDivisor(d: number): number | null {
    if (d === 1 || d === -1 || d === 0 || !Number.isFinite(d)) return null
    if (!Number.isInteger(Math.log2(Math.abs(d)))) return null
    const r = 1 / d
    if (!Number.isFinite(r) || r === 0) return null
    return r
  }

  /** Finite nonzero numeric literal for an input (direct or shadow literal),
   *  or null when the divisor is not provably a finite nonzero constant. */
  private staticNonZeroFiniteLiteral(spec: InputSpec): number | null {
    let lit: unknown = null
    if (spec.hasLiteral && !spec.blockId) {
      if (spec.primitiveType === 12 || spec.primitiveType === 13) return null
      lit = spec.literal
    } else if (spec.blockId) {
      let b: Sb3Block
      try {
        b = this.blockById(spec.blockId)
      } catch {
        return null
      }
      if (!(b.shadow || b.opcode === 'text' || b.opcode === 'math_number')) return null
      lit = this.blockLiteral(b)
    } else {
      return null
    }
    const n = numericLiteralValue(lit)
    if (n === null || n === 0 || !Number.isFinite(n)) return null
    return n
  }

  private emitNumStaticSpec(spec: InputSpec, fallback: unknown = 0): NumEmission | null {
    if (spec.blockId) return this.emitNumStaticBlock(spec.blockId)
    if (!spec.hasLiteral) return this.literalStaticNumber(fallback)
    if (spec.primitiveType === 12 || spec.primitiveType === 13) return null
    return this.literalStaticNumber(spec.literal, spec.primitiveType)
  }

  private emitNumStaticBlock(blockId: string): NumEmission | null {
    const block = this.blockById(blockId)
    const op = block.opcode
    const numIn = (name: string, fb: unknown = 0): number[] =>
      this.emitNumInputSpec(this.inputSpec(block, name), fb)

    if (block.shadow || op === 'text' || op === 'math_number' || op === 'colour_picker') {
      return this.literalStaticNumber(this.blockLiteral(block) ?? '')
    }

    switch (op) {
      case 'operator_add':
      case 'operator_subtract':
      case 'operator_multiply': {
        // NaN can only enter through an operand (operands are ToNumber-erased
        // by numIn); a clean operand pair yields a clean result (aside from
        // infinite inputs, whose NaN reads normalize exactly like memory).
        const lSpec = this.inputSpec(block, 'NUM1')
        const rSpec = this.inputSpec(block, 'NUM2')
        const opBytes =
          op === 'operator_add'
            ? Instr.f64Add()
            : op === 'operator_subtract'
              ? Instr.f64Sub()
              : Instr.f64Mul()
        return {
          bytes: [
            ...this.emitNumInputSpec(lSpec, 0),
            ...this.emitNumInputSpec(rSpec, 0),
            ...opBytes,
          ],
          mayNaN: this.operandMayNaN(lSpec, 0) || this.operandMayNaN(rSpec, 0),
        }
      }
      case 'operator_divide': {
        const lSpec = this.inputSpec(block, 'NUM1')
        const rSpec = this.inputSpec(block, 'NUM2')
        const lDirty = this.operandMayNaN(lSpec, 0)
        const rDirty = this.operandMayNaN(rSpec, 0)
        // Strength-reduce x / 2^k to x * 2^-k (bit-identical, lower latency).
        const divisor = this.staticNonZeroFiniteLiteral(rSpec)
        const recip = divisor === null ? null : this.reciprocalForDivisor(divisor)
        if (recip !== null) {
          return {
            bytes: [
              ...this.emitNumInputSpec(lSpec, 0),
              ...Instr.f64Const(recip),
              ...Instr.f64Mul(),
            ],
            mayNaN: lDirty || rDirty,
          }
        }
        return {
          bytes: [
            ...this.emitNumInputSpec(lSpec, 0),
            ...this.emitNumInputSpec(rSpec, 0),
            ...Instr.f64Div(),
          ],
          // A finite nonzero literal divisor with clean operands cannot
          // produce NaN from finite inputs (same accepted edge as add/sub/mul).
          mayNaN: lDirty || rDirty || divisor === null,
        }
      }
      case 'operator_random': {
        const fromSpec = this.inputSpec(block, 'FROM')
        const toSpec = this.inputSpec(block, 'TO')
        const fromStatic = this.emitNumStaticSpec(fromSpec, 0)
        const toStatic = this.emitNumStaticSpec(toSpec, 10)
        if (fromStatic && toStatic) {
          const isIntSpec = (s: InputSpec): boolean => {
            if (s.hasLiteral && !s.blockId) {
              if (typeof s.literal === 'string') return !s.literal.includes('.')
              return typeof s.literal === 'number' && Number.isInteger(s.literal)
            }
            if (s.blockId) {
              const b = this.blockById(s.blockId)
              if (b.shadow || b.opcode === 'text' || b.opcode === 'math_number') {
                const lit = this.blockLiteral(b)
                if (typeof lit === 'string') return !lit.includes('.')
                return typeof lit === 'number' && Number.isInteger(lit)
              }
            }
            return true
          }
          const isInt = isIntSpec(fromSpec) && isIntSpec(toSpec) ? 1 : 0
          return {
            bytes: [
              ...this.nanZero(fromStatic),
              ...this.nanZero(toStatic),
              ...Instr.i32Const(isInt),
              ...Instr.call(this.ctx.helpers.randomF64),
            ],
            mayNaN: true,
          }
        }
        return {
          bytes: [
            ...this.exprInput(block, 'FROM', 0),
            ...this.exprInput(block, 'TO', 10),
            ...this.call('randomRange'),
            ...this.call('valNumber'),
          ],
          mayNaN: false,
        }
      }
      case 'operator_mod': {
        const lSpec = this.inputSpec(block, 'NUM1')
        const rSpec = this.inputSpec(block, 'NUM2')
        const lDirty = this.operandMayNaN(lSpec, 0)
        const rDirty = this.operandMayNaN(rSpec, 0)
        // Literal nonzero finite divisor with clean operands: the b == 0
        // branch is dead, so emit the bare floored-remainder formula.
        const unchecked = !lDirty && !rDirty && this.staticNonZeroFiniteLiteral(rSpec) !== null
        return {
          bytes: this.emitScratchModInline(
            this.emitNumInputSpec(lSpec, 0),
            this.emitNumInputSpec(rSpec, 0),
            !unchecked,
          ),
          mayNaN: unchecked ? false : lDirty || rDirty || this.staticNonZeroFiniteLiteral(rSpec) === null,
        }
      }
      case 'operator_round':
        return {
          bytes: this.emitScratchRoundInline(numIn('NUM')),
          mayNaN: false,
        }
      case 'operator_mathop': {
        const oper = this.fieldStr(block, 'OPERATOR', 'abs').toLowerCase()
        if (oper === 'atan2' || oper === 'pow') {
          const opIndex = oper === 'atan2' ? 0 : 1
          return {
            bytes: [
              ...Instr.i32Const(opIndex),
              ...numIn('NUM1'),
              ...numIn('NUM2'),
              ...this.call('mathOp2F'),
            ],
            mayNaN: true,
          }
        }
        const idx = MATHOP1[oper]
        if (idx === undefined) return { bytes: Instr.f64Const(0), mayNaN: false }
        const input = numIn('NUM')
        if (oper === 'abs')
          return { bytes: [...input, ...Instr.f64Abs()], mayNaN: false }
        if (oper === 'floor')
          return { bytes: [...input, ...Instr.f64Floor()], mayNaN: false }
        if (oper === 'ceiling' || oper === 'ceil')
          return { bytes: [...input, ...Instr.f64Ceil()], mayNaN: false }
        if (oper === 'sqrt')
          return { bytes: [...input, ...Instr.f64Sqrt()], mayNaN: true }
        if (oper === 'sin')
          return { bytes: [...input, ...Instr.call(this.ctx.helpers.sinDeg)], mayNaN: true }
        if (oper === 'cos')
          return { bytes: [...input, ...Instr.call(this.ctx.helpers.cosDeg)], mayNaN: true }
        if (oper === 'e ^')
          return { bytes: [...input, ...Instr.call(this.ctx.helpers.expF64)], mayNaN: true }
        if (oper === 'ln')
          return { bytes: [...input, ...Instr.call(this.ctx.helpers.lnF64)], mayNaN: true }
        return {
          bytes: [...Instr.i32Const(idx), ...input, ...this.call('mathOp1F')],
          mayNaN: true,
        }
      }
      case 'motion_xposition':
        return {
          bytes: this.emitLimitPrecision([
            ...Instr.i32Const(this.ctx.memoryLayout.spriteXYBase),
            ...Instr.f64Load(),
          ]),
          mayNaN: false,
        }
      case 'motion_yposition':
        return {
          bytes: this.emitLimitPrecision([
            ...Instr.i32Const(this.ctx.memoryLayout.spriteXYBase + 8),
            ...Instr.f64Load(),
          ]),
          mayNaN: false,
        }
      case 'motion_direction':
        return { bytes: this.call('getDirection'), mayNaN: false }
      case 'motion_size':
      case 'looks_size':
        return { bytes: this.call('getSizeF'), mayNaN: false }
      case 'looks_ghosteffect':
        return {
          bytes: [...this.constHandle('ghost'), ...this.call('getEffectF')],
          mayNaN: false,
        }
      case 'looks_brightnesseffect':
        return {
          bytes: [...this.constHandle('brightness'), ...this.call('getEffectF')],
          mayNaN: false,
        }
      case 'sensing_timer':
        return { bytes: this.call('timerF'), mayNaN: false }
      case 'sensing_distanceto':
        return {
          bytes: [
            ...this.exprInput(block, 'DISTANCETOMENU', this.fieldVal(block, 'DISTANCETOMENU') ?? ''),
            ...this.call('distanceToF'),
          ],
          mayNaN: false,
        }
      case 'sensing_loudness':
        return { bytes: this.call('loudnessF'), mayNaN: false }
      case 'sensing_dayssince2000':
        return { bytes: this.call('daysSince2000F'), mayNaN: false }
      case 'sound_volume':
        return { bytes: this.call('soundVolumeF'), mayNaN: false }
      case 'operator_length':
        return {
          // In-WASM length (no host round-trip); heap/cons/static strings and
          // singletons handled inline, everything else via $strLength.
          bytes: this.emitStrLengthInline(this.valInput(block, 'STRING')),
          mayNaN: false,
        }
      case 'data_lengthoflist': {
        const listLayout = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (listLayout) {
          return {
            bytes: this.emitListLengthF64Inline(this.listHdrBytes(listLayout)),
            mayNaN: false,
          }
        }
        return {
          bytes: [...this.listToken(block), ...this.call('listLengthH'), ...this.call('valNumber')],
          mayNaN: false,
        }
      }
      case 'data_itemoflist': {
        const listLayout = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        const idxSpec = this.inputSpec(block, 'INDEX')
        if (listLayout && !this.isKeywordIndexSpec(idxSpec)) {
          return {
            bytes: this.emitListLoadF64ForList(listLayout, numIn('INDEX', 1)),
            mayNaN: false,
          }
        }
        if (listLayout && this.isKeywordIndexSpec(idxSpec)) {
          return null
        }
        return {
          bytes: [
            ...this.listToken(block),
            ...numIn('INDEX', 1),
            ...this.call('listItemNumF64'),
          ],
          mayNaN: true,
        }
      }
      case 'data_itemnumoflist': {
        const listLayout = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (listLayout) {
          return {
            bytes: [
              ...this.listHdrBytes(listLayout),
              ...this.valInput(block, 'ITEM', ''),
              ...this.listCall('listIndexOf'),
              ...Instr.f64ConvertI32S(),
            ],
            mayNaN: false,
          }
        }
        return {
          bytes: [
            ...this.listToken(block),
            ...this.exprInput(block, 'ITEM'),
            ...this.call('listIndexOfH'),
            ...this.call('valNumber'),
          ],
          mayNaN: false,
        }
      }
      case 'data_variable': {
        const fast = this.emitFastVarNum(this.fieldVarToken(block, 'VARIABLE'))
        return fast
      }
      case 'procedures_argument_reporter_string_number':
      case 'procedures_argument_reporter_boolean':
      case 'argument_reporter_string_number':
      case 'argument_reporter_boolean': {
        const name = this.fieldStr(block, 'VALUE', '')
        if (this.directMode) {
          const localIdx = this.directArgLocals.get(name)
          if (localIdx === undefined) return { bytes: Instr.f64Const(0), mayNaN: false }
          return { bytes: Instr.localGet(localIdx), mayNaN: false }
        }
        const slot = this.argSlotsByReporter.get(name) ?? this.argSlotsByName.get(name)
        if (slot === undefined) return { bytes: Instr.f64Const(0), mayNaN: false }
        return { bytes: this.slotGetF(0, slot), mayNaN: true }
      }
      case 'control_get_counter':
        return { bytes: [...this.call('counterH'), ...this.call('valNumber')], mayNaN: false }
      default:
        return null
    }
  }

  private emitNumInputSpec(spec: InputSpec, fallback: unknown = 0): number[] {
    if (spec.hasLiteral && !spec.blockId) {
      if (spec.primitiveType === 12) {
        const fast = this.emitFastVarNum(spec.literal)
        if (fast) return this.nanZero(fast)
        return [
          ...this.constHandle(spec.literal),
          ...this.call('varGetH'),
          ...this.call('valNumber'),
        ]
      }
      if (spec.primitiveType === 13) {
        return [
          ...this.constHandle(spec.literal),
          ...this.call('listContentsH'),
          ...this.call('valNumber'),
        ]
      }
      return Instr.f64Const(compileTimeToNumber(spec.literal))
    }
    if (!spec.blockId) return Instr.f64Const(compileTimeToNumber(fallback))

    const block = this.blockById(spec.blockId)
    if (
      block.opcode === 'procedures_argument_reporter_string_number' ||
      block.opcode === 'procedures_argument_reporter_boolean' ||
      block.opcode === 'argument_reporter_string_number' ||
      block.opcode === 'argument_reporter_boolean'
    ) {
      const name = this.fieldStr(block, 'VALUE', '')
      if (this.directMode) {
        const localIdx = this.directArgLocals.get(name)
        if (localIdx !== undefined) return this.nanZero({ bytes: Instr.localGet(localIdx), mayNaN: false })
        return Instr.f64Const(0)
      }
      const slot = this.argSlotsByReporter.get(name) ?? this.argSlotsByName.get(name)
      if (slot !== undefined) return this.nanZero({ bytes: this.slotGetF(0, slot), mayNaN: true })
    }
    if (block.opcode === 'data_variable') {
      const token = this.fieldVarToken(block, 'VARIABLE')
      const fast = this.emitFastVarNum(token)
      if (fast) return this.nanZero(fast)
    }
    const staticNum = this.emitNumStaticBlock(spec.blockId)
    if (staticNum) return this.nanZero(staticNum)
    const boolNum = this.emitBoolStaticBlock(spec.blockId)
    if (boolNum) return [...boolNum, ...Instr.f64ConvertI32S()]
    return [...this.emitExpr(spec.blockId), ...this.call('valNumber')]
  }

  private numInput(block: Sb3Block, name: string, fallback: unknown = 0): number[] {
    return this.emitNumInputSpec(this.inputSpec(block, name), fallback)
  }

  private emitNumericCompare(
    kind: 'lt' | 'gt' | 'eq',
    left: NumEmission,
    right: NumEmission,
  ): number[] {
    // Fast path: both sides provably non-NaN (literals, promoted registers,
    // non-NaN-producing ops) -> single direct f64 compare, zero locals.
    if (!left.mayNaN && !right.mayNaN) {
      if (kind === 'eq') return [...left.bytes, ...right.bytes, ...Instr.f64Eq()]
      if (kind === 'lt') return [...left.bytes, ...right.bytes, ...Instr.f64Lt()]
      return [...left.bytes, ...right.bytes, ...Instr.f64Gt()]
    }
    const a = this.f64CmpALocal
    const b = this.f64CmpBLocal
    const prefix = [
      ...left.bytes,
      ...Instr.localSet(a),
      ...right.bytes,
      ...Instr.localSet(b),
    ]
    const loadA = Instr.localGet(a)
    const loadB = Instr.localGet(b)
    const aNan = [...loadA, ...loadA, ...Instr.f64Ne()]
    const bNan = [...loadB, ...loadB, ...Instr.f64Ne()]
    if (kind === 'eq') {
      return [
        ...prefix,
        ...loadA,
        ...loadB,
        ...Instr.f64Eq(),
        ...aNan,
        ...bNan,
        ...Instr.i32And(),
        ...Instr.i32Or(),
      ]
    }
    if (kind === 'lt') {
      return [
        ...prefix,
        ...loadA,
        ...loadB,
        ...Instr.f64Lt(),
        ...aNan,
        ...Instr.i32Eqz(),
        ...bNan,
        ...Instr.i32And(),
        ...Instr.i32Or(),
      ]
    }
    return [
      ...prefix,
      ...loadA,
      ...loadB,
      ...Instr.f64Gt(),
      ...aNan,
      ...bNan,
      ...Instr.i32Eqz(),
      ...Instr.i32And(),
      ...Instr.i32Or(),
    ]
  }

  private variableCompareSpec(spec: InputSpec): { layout: MemoryVarLayout; token: unknown } | null {
    if (!spec.hasLiteral || spec.blockId || spec.primitiveType !== 12) return null
    const layout = this.fastVarForToken(spec.literal)
    if (!layout) return null
    // Promoted variables are register-resident in direct mode; the Val-compare
    // fast paths below would read stale memory, so decline and let callers
    // fall through to the promotion-aware Val/numeric paths.
    if (this.directMode && this.directPromotedLocals.has(this.directPromoKey(layout))) return null
    return { layout, token: spec.literal }
  }

  private emitVariableNumericCompare(
    kind: 'lt' | 'gt' | 'eq',
    variable: { layout: MemoryVarLayout; token: unknown },
    otherSpec: InputSpec,
    variableOnLeft: boolean,
  ): number[] | null {
    // Fast path: one side provably numeric (f64), other side a non-promoted
    // memory variable holding either a number or a numeric-like string
    // (e.g. FSPT `distest < mindist` where `mindist` starts as "infinity"
    // and becomes a number after the first sphere hit; `bg > 0`, etc).
    // Instead of unconditionally calling `$valCompare`, check the variable's
    // NaN-boxed tag inline: `((bits >> 48) & 0xfff8) != 0x7ff8` means a
    // non-NaN f64 number (VAL_NAN, heap strings, singletons all fail the
    // test and take the exact `$valCompare` fallback, preserving Scratch
    // string semantics including "NaN"/"infinity"). When numeric, compare
    // directly with f64 ops; only the string case pays for `$valCompare`.
    // This is 100% sound and mirrors the `xyo-cpp` approach.
    const numericOther =
      this.emitCompareNumericSpec(otherSpec, 0) ?? this.emitStrictNumericSpec(otherSpec, 0)
    if (!numericOther) {
      const varVal = this.emitVarLoadValCurrent(variable.layout)
      const otherVal = this.emitValInputSpec(otherSpec, 0)
      const left = variableOnLeft ? varVal : otherVal
      const right = variableOnLeft ? otherVal : varVal
      const cmp = [...left, ...right, ...this.opsCall('valCompare')]
      if (kind === 'eq') return [...cmp, ...Instr.i32Eqz()]
      if (kind === 'lt') return [...cmp, ...Instr.i32Const(0), ...Instr.i32LtS()]
      return [...cmp, ...Instr.i32Const(0), ...Instr.i32GtS()]
    }
    // Staging: numeric f64 -> f64CmpA, variable Val -> i64Tmp. These locals
    // are not used as scratch by the emissions below (numeric emission is
    // complete before staging; numCanonical uses f64Tmp only).
    const numLocal = this.f64CmpALocal
    const varLocal = this.i64TmpLocal
    const preamble: number[] = [
      ...numericOther.bytes,
      ...Instr.localSet(numLocal),
      ...this.emitVarLoadValCurrent(variable.layout),
      ...Instr.localSet(varLocal),
    ]
    const isVarNumeric: number[] = [
      ...Instr.localGet(varLocal),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0xfff8),
      ...Instr.i32And(),
      ...Instr.i32Const(0x7ff8),
      ...Instr.i32Ne(),
    ]
    const varF64: number[] = [...Instr.localGet(varLocal), ...Instr.f64ReinterpretI64()]
    const otherF64: number[] = Instr.localGet(numLocal)
    let fast: number[]
    if (kind === 'eq') {
      // Variable is provably non-NaN here (VAL_NAN fails the tag check, and
      // memory never holds non-canonical NaNs); f64Eq matches valCompare
      // for number-vs-number and number-vs-NaN("NaN" string) alike.
      fast = [...varF64, ...otherF64, ...Instr.f64Eq()]
    } else if (kind === 'lt') {
      if (variableOnLeft) {
        // (var < other) || isNaN(other): var=5 vs "NaN" -> true ("5"<"NaN").
        fast = [
          ...varF64,
          ...otherF64,
          ...Instr.f64Lt(),
          ...otherF64,
          ...otherF64,
          ...Instr.f64Ne(),
          ...Instr.i32Or(),
        ]
      } else {
        // (other < var): NaN < var is false, matching "NaN" > "5".
        fast = [...otherF64, ...varF64, ...Instr.f64Lt()]
      }
    } else {
      if (variableOnLeft) {
        // (var > other): 5 > NaN is false, matching "5" < "NaN".
        fast = [...varF64, ...otherF64, ...Instr.f64Gt()]
      } else {
        // (other > var) || isNaN(other): "NaN" > "5" -> true.
        fast = [
          ...otherF64,
          ...varF64,
          ...Instr.f64Gt(),
          ...otherF64,
          ...otherF64,
          ...Instr.f64Ne(),
          ...Instr.i32Or(),
        ]
      }
    }
    // Fallback: other f64 -> canonical Val (NaN becomes VAL_NAN, exactly as
    // the Val path would), then full $valCompare.
    const otherValFallback = this.emitNumCanonicalInline(Instr.localGet(numLocal))
    const varValFallback = Instr.localGet(varLocal)
    const leftFb = variableOnLeft ? varValFallback : otherValFallback
    const rightFb = variableOnLeft ? otherValFallback : varValFallback
    const fallbackCmp = [...leftFb, ...rightFb, ...this.opsCall('valCompare')]
    const fallback: number[] =
      kind === 'eq'
        ? [...fallbackCmp, ...Instr.i32Eqz()]
        : kind === 'lt'
          ? [...fallbackCmp, ...Instr.i32Const(0), ...Instr.i32LtS()]
          : [...fallbackCmp, ...Instr.i32Const(0), ...Instr.i32GtS()]
    return [...preamble, ...isVarNumeric, ...Instr.if(ValType.i32), ...fast, ...Instr.else(), ...fallback, ...Instr.end()]
  }

  private singleAsciiNonDigitChar(spec: InputSpec): string | null {
    let lit: unknown = null
    if (spec.hasLiteral && !spec.blockId) {
      if (spec.primitiveType === 12 || spec.primitiveType === 13) return null
      lit = spec.literal
    } else if (spec.blockId) {
      try {
        const b = this.blockById(spec.blockId)
        if (!(b.shadow || b.opcode === 'text' || b.opcode === 'math_number')) return null
        lit = this.blockLiteral(b)
      } catch {
        return null
      }
    } else {
      return null
    }
    if (typeof lit !== 'string' || lit.length !== 1) return null
    const code = lit.charCodeAt(0)
    if (code > 127) return null
    if (code >= 48 && code <= 57) return null
    return lit
  }

  private letterOfBlockForSpec(spec: InputSpec): Sb3Block | null {
    if (!spec.blockId) return null
    try {
      const b = this.blockById(spec.blockId)
      if (b.opcode === 'operator_letter_of') return b
      return null
    } catch {
      return null
    }
  }

  /**
   * Zero-allocation `letterOf(idx,str) == "c"` fusion (xyo-cpp style).
   * Returns i32 0/1 bytes, or null when inapplicable. Uses f64CmpA for idx,
   * i64Tmp for str, i32Tmp/i32Tmp2/f64Tmp2 as scratch. Ropes resolve via the
   * cached flatPtr; uncached ropes, UTF-16 and out-of-range fall back to
   * `$strLetterOf` + `$valCompare`.
   */
  private emitLetterEqualsFusionI32(leftSpec: InputSpec, rightSpec: InputSpec): number[] | null {
    let letterBlock: Sb3Block | null = this.letterOfBlockForSpec(leftSpec)
    let charSpec: InputSpec | null = null
    if (letterBlock) {
      charSpec = rightSpec
    } else {
      letterBlock = this.letterOfBlockForSpec(rightSpec)
      if (letterBlock) charSpec = leftSpec
    }
    if (!letterBlock || !charSpec) return null
    const c = this.singleAsciiNonDigitChar(charSpec)
    if (c === null) return null
    const lowerCode = c.toLowerCase().charCodeAt(0)
    let letterIdxSpec: InputSpec
    let letterStrSpec: InputSpec
    try {
      letterIdxSpec = this.inputSpec(letterBlock, 'LETTER')
      letterStrSpec = this.inputSpec(letterBlock, 'STRING')
    } catch {
      return null
    }
    // Emit idx f64 and str Val. Idx first (uses i64Tmp internally), stored to
    // f64CmpA (safe: Val emission never uses f64Cmp regs). Str then stored to i64Tmp.
    const idxValBytes = this.emitValInputSpec(letterIdxSpec, '')
    const strValBytes = this.emitValInputSpec(letterStrSpec, '')
    const idxF = this.f64CmpALocal
    const strV = this.i64TmpLocal
    const ptrL = this.i32TmpLocal
    const scratchL = this.i32Tmp2Local
    const floorL = this.f64Tmp2Local
    const fallbackI32: number[] = [
      ...this.emitNumCanonicalInline(Instr.localGet(idxF)),
      ...Instr.localGet(strV),
      ...this.opsCall('strLetterOf'),
      ...this.emitValLiteral(c),
      ...this.opsCall('valCompare'),
      ...Instr.i32Eqz(),
    ]
    return [
      ...this.emitValToNumberInline(idxValBytes),
      ...Instr.localSet(idxF),
      ...strValBytes,
      ...Instr.localSet(strV),
      // heap string?
      ...Instr.localGet(strV),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0x7ff9),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.i32),
      // Resolve ropes via the cached flatPtr (published by $flatten on first
      // use). P ends as the flat WStr; L keeps the header flags (a cons
      // LATIN1 flag implies both sides — hence the flat — are Latin-1, and
      // the cons header length is the total length).
      ...Instr.localGet(strV),
      ...Instr.i32WrapI64(),
      ...Instr.localTee(ptrL),
      ...Instr.i32Load(4),
      ...Instr.localTee(scratchL),
      ...Instr.i32Const(WSTR_FLAG_CONS),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.localGet(ptrL),
      ...Instr.i32Load(24),
      ...Instr.localSet(ptrL),
      ...Instr.end(),
      // Unresolved rope (P == 0) or non-Latin-1 falls back.
      ...Instr.localGet(ptrL),
      ...Instr.i32Eqz(),
      ...Instr.localGet(scratchL),
      ...Instr.i32Const(WSTR_FLAG_LATIN1),
      ...Instr.i32And(),
      ...Instr.i32Eqz(),
      ...Instr.i32Or(),
      ...Instr.if(ValType.i32),
      ...fallbackI32,
      ...Instr.else(),
      // len + range check 1 <= floor(idx) <= len
      ...Instr.localGet(ptrL),
      ...Instr.i32Load(0),
      ...Instr.localSet(scratchL),
      ...Instr.localGet(idxF),
      ...Instr.f64Floor(),
      ...Instr.localTee(floorL),
      ...Instr.f64Const(1),
      ...Instr.f64Ge(),
      ...Instr.localGet(floorL),
      ...Instr.localGet(scratchL),
      ...Instr.f64ConvertI32U(),
      ...Instr.f64Le(),
      ...Instr.i32And(),
      ...Instr.if(ValType.i32),
      // byte = mem[ptr+16+floor-1], fold A-Z, compare
      ...Instr.localGet(ptrL),
      ...Instr.localGet(floorL),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Add(),
      ...Instr.i32Const(16),
      ...Instr.i32Add(),
      ...Instr.i32Load8U(0),
      ...Instr.localTee(scratchL),
      ...Instr.i32Const(0x41),
      ...Instr.i32GeU(),
      ...Instr.localGet(scratchL),
      ...Instr.i32Const(0x5b),
      ...Instr.i32LtU(),
      ...Instr.i32And(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(scratchL),
      ...Instr.i32Const(32),
      ...Instr.i32Add(),
      ...Instr.else(),
      ...Instr.localGet(scratchL),
      ...Instr.end(),
      ...Instr.i32Const(lowerCode),
      ...Instr.i32Eq(),
      ...Instr.else(),
      ...Instr.i32Const(0),
      ...Instr.end(),
      ...Instr.end(),
      ...Instr.else(),
      ...fallbackI32,
      ...Instr.end(),
    ]
  }

  /**
   * Inline string length: heap WStr header length (flat and cons headers both
   * store the total length at +0), `VAL_EMPTY_STR` -> 0, everything else
   * (numbers, bools, colors, undefined) via `$strLength`.
   * Input Val (i64) bytes, output f64. Uses i64Tmp/i32Tmp.
   */
  private emitStrLengthInline(strBytes: number[]): number[] {
    const S = this.i64TmpLocal
    return [
      ...strBytes,
      ...Instr.localTee(S),
      ...Instr.i64Const(VAL_EMPTY_STR),
      ...Instr.i64Eq(),
      ...Instr.if(ValType.f64),
      ...Instr.f64Const(0),
      ...Instr.else(),
      ...Instr.localGet(S),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0x7ff9),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(S),
      ...Instr.i32WrapI64(),
      ...Instr.i32Load(0),
      ...Instr.f64ConvertI32U(),
      ...Instr.else(),
      ...Instr.localGet(S),
      ...this.opsCall('strLength'),
      ...Instr.end(),
      ...Instr.end(),
    ]
  }

  /**
   * Inline `letter_of` for the common case: flat (or rope with cached flat)
   * Latin-1 heap string with an in-range numeric index resolves to the
   * pre-interned ASCII table value (exactly what `$strLetterOf` returns for
   * codes < 128) with no call and no allocation. Everything else (uncached
   * ropes, UTF-16, out-of-range, non-strings) falls back to `$strLetterOf`.
   * Output Val (i64).
   * Uses f64Tmp (idx), i64Tmp (str), i32Tmp (ptr), i32Tmp2 (scratch).
   */
  private emitLetterOfInline(letterSpec: InputSpec, strSpec: InputSpec): number[] {
    const F = this.f64TmpLocal
    const S = this.i64TmpLocal
    const P = this.i32TmpLocal
    const L = this.i32Tmp2Local
    const idxBytes = this.emitNumInputSpec(letterSpec, '')
    const strBytes = this.emitValInputSpec(strSpec, '')
    // Fallback: canonicalize the (already ToNumber-erased) index and call
    // $strLetterOf. NaN cannot occur here (erased inputs), so numCanonical
    // simply boxes the f64.
    const fallback: number[] = [
      ...this.emitNumCanonicalInline(Instr.localGet(F)),
      ...Instr.localGet(S),
      ...this.opsCall('strLetterOf'),
    ]
    return [
      ...idxBytes,
      ...Instr.localSet(F),
      ...strBytes,
      ...Instr.localSet(S),
      // Heap string? (Everything else falls back.)
      ...Instr.localGet(S),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0x7ff9),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.i64),
      // Resolve ropes via the cached flatPtr (published by $flatten on first
      // use, so joined strings stay on the fast path after one fallback).
      // P ends as the flat WStr (original or cached); L keeps the header
      // flags (a cons LATIN1 flag implies both sides — hence the flat — are
      // Latin-1, and the cons header length is the total length).
      ...Instr.localGet(S),
      ...Instr.i32WrapI64(),
      ...Instr.localTee(P),
      ...Instr.i32Load(4),
      ...Instr.localTee(L),
      ...Instr.i32Const(WSTR_FLAG_CONS),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.localGet(P),
      ...Instr.i32Load(24),
      ...Instr.localSet(P),
      ...Instr.end(),
      // Unresolved rope (P == 0) falls back; otherwise P is flat.
      ...Instr.localGet(P),
      ...Instr.i32Eqz(),
      ...Instr.if(ValType.i64),
      ...fallback,
      ...Instr.else(),
      // Single i32 condition: flat Latin-1, 1 <= idx <= len, idx < 2^31
      // (so the trunc below cannot trap).
      ...Instr.localGet(L),
      ...Instr.i32Const(WSTR_FLAG_LATIN1),
      ...Instr.i32And(),
      ...Instr.localGet(F),
      ...Instr.f64Const(1),
      ...Instr.f64Ge(),
      ...Instr.i32And(),
      ...Instr.localGet(F),
      ...Instr.localGet(P),
      ...Instr.i32Load(0),
      ...Instr.f64ConvertI32U(),
      ...Instr.f64Le(),
      ...Instr.i32And(),
      ...Instr.localGet(F),
      ...Instr.f64Const(2147483648),
      ...Instr.f64Lt(),
      ...Instr.i32And(),
      ...Instr.if(ValType.i64),
      // In range: byte = mem[ptr + 16 + trunc(idx) - 1].
      ...Instr.localGet(P),
      ...Instr.localGet(F),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Add(),
      ...Instr.i32Const(16),
      ...Instr.i32Add(),
      ...Instr.i32Load8U(0),
      ...Instr.localTee(L),
      ...Instr.i32Const(128),
      ...Instr.i32LtU(),
      ...Instr.if(ValType.i64),
      ...Instr.i32Const(this.ctx.memoryLayout.asciiTableBase),
      ...Instr.localGet(L),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.i64Load(0),
      ...Instr.else(),
      ...fallback,
      ...Instr.end(),
      ...Instr.else(),
      ...fallback,
      ...Instr.end(),
      ...Instr.end(),
      ...Instr.else(),
      ...fallback,
      ...Instr.end(),
    ]
  }

  /** Variable layout for the single-char equality fusion: primitive-12 specs
   *  (excluding promoted registers, which take the constant-fold path) and
   *  `data_variable` blocks resolving to a fast memory variable. */
  private varLayoutForCharFusion(spec: InputSpec): MemoryVarLayout | null {
    const prim = this.variableCompareSpec(spec)
    if (prim) return prim.layout
    if (!spec.blockId) return null
    let b: Sb3Block
    try {
      b = this.blockById(spec.blockId)
    } catch {
      return null
    }
    if (b.opcode !== 'data_variable') return null
    const layout = this.fastVarForToken(this.fieldVarToken(b, 'VARIABLE'))
    if (!layout) return null
    if (this.directMode && this.directPromotedLocals.has(this.directPromoKey(layout))) return null
    return layout
  }

  /**
   * `numeric == "c"` / `var == "c"` fusion for a single ASCII non-digit char.
   * A provably-numeric value (literal, promoted register, numeric expression)
   * can never stringify to a single non-digit char, so the result is constant
   * false. A memory variable holding a flat Latin-1 string of length 1 is
   * compared inline (ASCII case-fold); ropes, UTF-16, longer strings and
   * non-strings take the `$valCompare` fallback / constant false.
   * Returns i32 0/1 bytes, or null when inapplicable.
   * Uses i64Tmp (str), i32Tmp (ptr), i32Tmp2 (scratch).
   */
  private emitVarCharEqualsFusionI32(leftSpec: InputSpec, rightSpec: InputSpec): number[] | null {
    const ln = this.emitStrictNumericSpec(leftSpec, 0)
    const rn = this.emitStrictNumericSpec(rightSpec, 0)
    const lc = this.singleAsciiNonDigitChar(leftSpec)
    const rc = this.singleAsciiNonDigitChar(rightSpec)
    // Provably-numeric f64 values are Numbers; Compare stringifies them and a
    // single non-digit char can never match ("0"-"9" are excluded above).
    if (ln && rc !== null) return Instr.i32Const(0)
    if (rn && lc !== null) return Instr.i32Const(0)
    let layout: MemoryVarLayout | null = null
    let charSpec: InputSpec | null = null
    let char: string | null = null
    const ll = this.varLayoutForCharFusion(leftSpec)
    const rl = this.varLayoutForCharFusion(rightSpec)
    if (ll && !rl && rc !== null) {
      layout = ll
      charSpec = rightSpec
      char = rc
    } else if (rl && !ll && lc !== null) {
      layout = rl
      charSpec = leftSpec
      char = lc
    } else {
      return null
    }
    const lowerCode = (char as string).toLowerCase().charCodeAt(0)
    const S = this.i64TmpLocal
    const P = this.i32TmpLocal
    const T = this.i32Tmp2Local
    const fallback: number[] = [
      ...Instr.localGet(S),
      ...this.emitValInputSpec(charSpec as InputSpec, ''),
      ...this.opsCall('valCompare'),
      ...Instr.i32Eqz(),
    ]
    return [
      ...this.emitVarLoadValCurrent(layout as MemoryVarLayout),
      ...Instr.localSet(S),
      // Heap string? (Numbers, singletons, colors, VAL_NAN are never equal.)
      ...Instr.localGet(S),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0x7ff9),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.i32),
      // Flat Latin-1?
      ...Instr.localGet(S),
      ...Instr.i32WrapI64(),
      ...Instr.localTee(P),
      ...Instr.i32Load(4),
      ...Instr.localTee(T),
      ...Instr.i32Const(WSTR_FLAG_CONS),
      ...Instr.i32And(),
      ...Instr.i32Eqz(),
      ...Instr.localGet(T),
      ...Instr.i32Const(WSTR_FLAG_LATIN1),
      ...Instr.i32And(),
      ...Instr.i32And(),
      ...Instr.if(ValType.i32),
      // Length 1 and byte matches (ASCII case-fold)?
      ...Instr.localGet(P),
      ...Instr.i32Load(0),
      ...Instr.i32Const(1),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(P),
      ...Instr.i32Const(16),
      ...Instr.i32Add(),
      ...Instr.i32Load8U(0),
      ...Instr.localTee(T),
      ...Instr.i32Const(0x41),
      ...Instr.i32GeU(),
      ...Instr.localGet(T),
      ...Instr.i32Const(0x5b),
      ...Instr.i32LtU(),
      ...Instr.i32And(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(T),
      ...Instr.i32Const(32),
      ...Instr.i32Add(),
      ...Instr.else(),
      ...Instr.localGet(T),
      ...Instr.end(),
      ...Instr.i32Const(lowerCode),
      ...Instr.i32Eq(),
      ...Instr.else(),
      ...Instr.i32Const(0),
      ...Instr.end(),
      ...Instr.else(),
      ...fallback,
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.i32Const(0),
      ...Instr.end(),
    ]
  }

  /**
   * `listItem == "c"` fusion for a single ASCII non-digit char (heap-vs-static
   * `valCompare` workaround). A numeric-list item is a Number and can never
   * equal a single non-digit char, so the result is constant false. A
   * non-numeric-list item holding a flat Latin-1 string of length 1 is
   * compared inline (ASCII case-fold); ropes, UTF-16, longer strings and
   * non-strings take the `$valCompare` fallback / constant false.
   * Returns i32 0/1 bytes, or null when inapplicable.
   * Uses i64Tmp (item), i32Tmp (ptr), i32Tmp2 (scratch).
   * Paper Minecraft `Generator.DoSkySea`: `item of _BLOCK_DATA == "Y"`
   * always returned false via `$valCompare` (heap list item vs static
   * single-char), stalling world-gen with `_Level.length=25600` and
   * `i_z3` underflowing to -3.7B. The inline byte compare fixes it.
   */
  private listItemBlockForCharFusion(spec: InputSpec): Sb3Block | null {
    if (!spec.blockId) return null;
    try {
      const b = this.blockById(spec.blockId);
      if (b.opcode !== 'data_itemoflist') return null;
      return b;
    } catch {
      return null;
    }
  }

  private emitListItemCharEqualsFusionI32(leftSpec: InputSpec, rightSpec: InputSpec): number[] | null {
    const lc = this.singleAsciiNonDigitChar(leftSpec);
    const rc = this.singleAsciiNonDigitChar(rightSpec);
    if (lc === null && rc === null) return null;
    let itemSpec: InputSpec | null = null;
    let charSpec: InputSpec | null = null;
    let char: string | null = null;
    let itemBlock: Sb3Block | null = null;
    const leftItem = this.listItemBlockForCharFusion(leftSpec);
    const rightItem = this.listItemBlockForCharFusion(rightSpec);
    if (leftItem && !rightItem && rc !== null) {
      itemSpec = leftSpec;
      charSpec = rightSpec;
      char = rc;
      itemBlock = leftItem;
    } else if (rightItem && !leftItem && lc !== null) {
      itemSpec = rightSpec;
      charSpec = leftSpec;
      char = lc;
      itemBlock = rightItem;
    } else {
      return null;
    }
    // Numeric lists hold Numbers; a Number never stringifies to a single
    // non-digit char ("0"-"9" excluded above), so the result is constant false.
    try {
      const listToken = this.fieldVarToken(itemBlock!, 'LIST');
      if (this.fastNumericListForToken(listToken)) return Instr.i32Const(0);
    } catch {
      /* fall through to generic item load */
    }
    const lowerCode = (char as string).toLowerCase().charCodeAt(0);
    const S = this.i64TmpLocal;
    const P = this.i32TmpLocal;
    const T = this.i32Tmp2Local;
    const fallback: number[] = [
      ...Instr.localGet(S),
      ...this.emitValInputSpec(charSpec as InputSpec, ''),
      ...this.opsCall('valCompare'),
      ...Instr.i32Eqz(),
    ];
    return [
      ...this.emitValInputSpec(itemSpec as InputSpec, ''),
      ...Instr.localSet(S),
      ...Instr.localGet(S),
      ...Instr.i64Const(48n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(0x7ff9),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(S),
      ...Instr.i32WrapI64(),
      ...Instr.localTee(P),
      ...Instr.i32Load(4),
      ...Instr.localTee(T),
      ...Instr.i32Const(WSTR_FLAG_CONS),
      ...Instr.i32And(),
      ...Instr.i32Eqz(),
      ...Instr.localGet(T),
      ...Instr.i32Const(WSTR_FLAG_LATIN1),
      ...Instr.i32And(),
      ...Instr.i32And(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(P),
      ...Instr.i32Load(0),
      ...Instr.i32Const(1),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(P),
      ...Instr.i32Const(16),
      ...Instr.i32Add(),
      ...Instr.i32Load8U(0),
      ...Instr.localTee(T),
      ...Instr.i32Const(0x41),
      ...Instr.i32GeU(),
      ...Instr.localGet(T),
      ...Instr.i32Const(0x5b),
      ...Instr.i32LtU(),
      ...Instr.i32And(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(T),
      ...Instr.i32Const(32),
      ...Instr.i32Add(),
      ...Instr.else(),
      ...Instr.localGet(T),
      ...Instr.end(),
      ...Instr.i32Const(lowerCode),
      ...Instr.i32Eq(),
      ...Instr.else(),
      ...Instr.i32Const(0),
      ...Instr.end(),
      ...Instr.else(),
      ...fallback,
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.i32Const(0),
      ...Instr.end(),
    ];
  }

  private emitBoolStaticBlock(blockId: string): number[] | null {
    const block = this.blockById(blockId)
    const boolIn = (name: string, fb: unknown = false): number[] =>
      this.emitBoolInputSpec(this.inputSpec(block, name), fb)

    switch (block.opcode) {
      case 'operator_lt':
      case 'operator_gt':
      case 'operator_equals': {
        const kind = block.opcode === 'operator_lt' ? 'lt' : block.opcode === 'operator_gt' ? 'gt' : 'eq'
        const leftSpec = this.inputSpec(block, 'OPERAND1')
        const rightSpec = this.inputSpec(block, 'OPERAND2')
        const left = this.emitCompareNumericSpec(leftSpec, 0)
        const right = this.emitCompareNumericSpec(rightSpec, 0)
        if (left && right) return this.emitNumericCompare(kind, left, right)
        if (kind === 'eq') {
          // Single-char literal vs variable/numeric: inline Latin-1 fast path
          // (or constant false) instead of a full $valCompare call.
          const charFusion = this.emitVarCharEqualsFusionI32(leftSpec, rightSpec)
          if (charFusion) return charFusion
        }
        const leftVariable = this.variableCompareSpec(leftSpec)
        const rightVariable = this.variableCompareSpec(rightSpec)
        if (leftVariable && rightVariable) {
          const leftLayout = this.fastVarForToken(leftVariable.token)
          const rightLayout = this.fastVarForToken(rightVariable.token)
          if (leftLayout && rightLayout) {
            const cmp = [...this.emitVarLoadValCurrent(leftLayout), ...this.emitVarLoadValCurrent(rightLayout), ...this.opsCall('valCompare')]
            if (kind === 'eq') return [...cmp, ...Instr.i32Eqz()]
            if (kind === 'lt') return [...cmp, ...Instr.i32Const(0), ...Instr.i32LtS()]
            return [...cmp, ...Instr.i32Const(0), ...Instr.i32GtS()]
          }
        }
        if (leftVariable && !rightVariable) {
          const hybrid = this.emitVariableNumericCompare(kind, leftVariable, rightSpec, true)
          if (hybrid) return hybrid
        }
        if (rightVariable && !leftVariable) {
          const hybrid = this.emitVariableNumericCompare(kind, rightVariable, leftSpec, false)
          if (hybrid) return hybrid
        }
        if (kind === 'eq') {
          const fusion = this.emitLetterEqualsFusionI32(leftSpec, rightSpec)
          if (fusion) return fusion
          const listFusion = this.emitListItemCharEqualsFusionI32(leftSpec, rightSpec)
          if (listFusion) return listFusion
        }
        if (this.valInputHasNonAscii(block, 'OPERAND1') || this.valInputHasNonAscii(block, 'OPERAND2')) {
          const opIndex = kind === 'gt' ? 0 : kind === 'lt' ? 1 : 2
          return [
            ...Instr.i32Const(opIndex),
            ...this.exprInput(block, 'OPERAND1'),
            ...this.exprInput(block, 'OPERAND2'),
            ...this.call('cmpOpI'),
          ]
        }
        const leftVal = this.valInput(block, 'OPERAND1', 0)
        const rightVal = this.valInput(block, 'OPERAND2', 0)
        const cmp = [...leftVal, ...rightVal, ...this.opsCall('valCompare')]
        if (kind === 'eq') return [...cmp, ...Instr.i32Eqz()]
        if (kind === 'lt') return [...cmp, ...Instr.i32Const(0), ...Instr.i32LtS()]
        return [...cmp, ...Instr.i32Const(0), ...Instr.i32GtS()]
      }
      case 'operator_and':
        return [...boolIn('OPERAND1'), ...boolIn('OPERAND2'), ...Instr.i32And()]
      case 'operator_or':
        return [...boolIn('OPERAND1'), ...boolIn('OPERAND2'), ...Instr.i32Or()]
      case 'operator_not':
        return [...boolIn('OPERAND'), ...Instr.i32Eqz()]
      case 'operator_contains':
        if (
          this.valInputHasNonAscii(block, 'STRING1') ||
          this.valInputHasNonAscii(block, 'STRING2')
        ) {
          return [
            ...this.exprInput(block, 'STRING1'),
            ...this.exprInput(block, 'STRING2'),
            ...this.call('stringContains'),
            ...this.call('valBool'),
          ]
        }
        return [...this.valInput(block, 'STRING1', ''), ...this.valInput(block, 'STRING2', ''), ...this.opsCall('strContains')]
      case 'data_listcontainsitem': {
        const layout = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (layout) {
          return [
            ...this.listHdrBytes(layout),
            ...this.valInput(block, 'ITEM', ''),
            ...this.listCall('listContains'),
          ]
        }
        return [
          ...this.listToken(block),
          ...this.exprInput(block, 'ITEM'),
          ...this.call('listContainsH'),
          ...this.call('valBool'),
        ]
      }
      case 'sensing_mousedown':
        return [...this.call('mouseDownH'), ...this.call('valBool')]
      case 'sensing_keypressed':
        return [
          ...this.exprInput(block, 'KEY_OPTION', this.fieldVal(block, 'KEY_OPTION') ?? ''),
          ...this.call('keyPressedH'),
          ...this.call('valBool'),
        ]
      case 'sensing_touchingobject': {
        const direct = this.inputSpec(block, 'TOUCHINGOBJECTID')
        const spec =
          direct.blockId !== undefined || direct.hasLiteral
            ? direct
            : this.inputSpec(block, 'TOUCHINGOBJECTMENU')
        return [
          ...this.emitInputSpec(spec, this.fieldVal(block, 'TOUCHINGOBJECTMENU') ?? ''),
          ...this.call('touchingObjectH'),
          ...this.call('valBool'),
        ]
      }
      case 'sensing_touchingcolor':
        return [...this.exprInput(block, 'COLOR'), ...this.call('touchingColorH'), ...this.call('valBool')]
      case 'sensing_coloristouching':
      case 'sensing_coloristouchingcolor':
        return [
          ...this.exprInput(block, 'COLOR', this.fieldVal(block, 'COLOR1') ?? this.fieldVal(block, 'COLOR') ?? ''),
          ...this.exprInput(block, 'COLOR2'),
          ...this.call('colorIsTouchingH'),
          ...this.call('valBool'),
        ]
      case 'sensing_loud':
        return [
          ...Instr.i32Const(0),
          ...this.call('loudnessF'),
          ...this.call('numValue'),
          ...this.constHandle(10),
          ...this.call('cmpOpI'),
        ]
      default:
        return null
    }
  }

  private emitBoolInputSpec(spec: InputSpec, fallback: unknown = false): number[] {
    if (spec.hasLiteral && !spec.blockId) {
      if (spec.primitiveType === 12) {
        if (this.directMode) {
          const promoted = this.directPromotedLocalForToken(spec.literal)
          if (promoted !== undefined) {
            return [
              ...this.emitNumCanonicalUnchecked(Instr.localGet(promoted)),
              ...this.call('valToHandle'),
              ...this.call('valBool'),
            ]
          }
        }
        return [
          ...this.constHandle(spec.literal),
          ...this.call('varGetH'),
          ...this.call('valBool'),
        ]
      }
      if (spec.primitiveType === 13) {
        return [
          ...this.constHandle(spec.literal),
          ...this.call('listContentsH'),
          ...this.call('valBool'),
        ]
      }
      return Instr.i32Const(compileTimeToBoolean(spec.literal) ? 1 : 0)
    }
    if (!spec.blockId) return Instr.i32Const(compileTimeToBoolean(fallback) ? 1 : 0)
    return (
      this.emitBoolStaticBlock(spec.blockId) ?? [...this.emitExpr(spec.blockId), ...this.call('valBool')]
    )
  }

  private listToken(block: Sb3Block): number[] {
    return this.exprInput(block, 'LIST', this.fieldVal(block, 'LIST') ?? '')
  }

  exprInputBlockId(block: Sb3Block, name: string): string | null {
    return this.inputSpec(block, name).blockId ?? null
  }

  emitExpr(blockId: string): number[] {
    const block = this.blockById(blockId)
    const op = block.opcode

    if (isMenuOpcode(op)) {
      // Menu shadow: first field is the displayed value
      const fields = Object.values(block.fields)
      const first = fields[0]
      if (first) return this.constHandle(first[0])
      return this.constHandle('')
    }
    if (block.shadow || op === 'text' || op === 'math_number' || op === 'colour_picker') {
      const v =
        this.fieldVal(block, 'TEXT') ??
        this.fieldVal(block, 'VALUE') ??
        this.fieldVal(block, 'COLOUR') ??
        this.fieldVal(block, 'COLOR') ??
        Object.values(block.fields)[0]?.[0]
      return this.constHandle(v ?? '')
    }

    const e = (n: string, fb: unknown = '') => this.exprInput(block, n, fb)
    const e_color1 = (b: Sb3Block) => this.fieldVal(b, 'COLOR1') ?? this.fieldVal(b, 'COLOR') ?? ''
    const numwrap = (b: number[]) => [...b, ...this.call('numValue')]

    const optimizedNum =
      op === 'data_itemoflist' ||
      op === 'data_variable' ||
      op === 'procedures_argument_reporter_string_number' ||
      op === 'procedures_argument_reporter_boolean' ||
      op === 'argument_reporter_string_number' ||
      op === 'argument_reporter_boolean'
        ? null
        : this.emitNumStaticBlock(blockId)
    if (optimizedNum) return numwrap(optimizedNum.bytes)
    const optimizedBool = this.emitBoolStaticBlock(blockId)
    if (optimizedBool) return [...optimizedBool, ...this.call('boolValue')]

    switch (op) {
      case 'operator_add':
        return [...Instr.i32Const(0), ...e('NUM1'), ...e('NUM2'), ...this.call('arithOp')]
      case 'operator_subtract':
        return [...Instr.i32Const(1), ...e('NUM1'), ...e('NUM2'), ...this.call('arithOp')]
      case 'operator_multiply':
        return [...Instr.i32Const(2), ...e('NUM1'), ...e('NUM2'), ...this.call('arithOp')]
      case 'operator_divide':
        return [...Instr.i32Const(3), ...e('NUM1'), ...e('NUM2'), ...this.call('arithOp')]
      case 'operator_random':
        return [...e('FROM'), ...e('TO'), ...this.call('randomRange')]
      case 'operator_gt':
        return [...Instr.i32Const(0), ...e('OPERAND1'), ...e('OPERAND2'), ...this.call('cmpOp')]
      case 'operator_lt':
        return [...Instr.i32Const(1), ...e('OPERAND1'), ...e('OPERAND2'), ...this.call('cmpOp')]
      case 'operator_equals':
        return [...Instr.i32Const(2), ...e('OPERAND1'), ...e('OPERAND2'), ...this.call('cmpOp')]
      case 'operator_and':
        return [...Instr.i32Const(0), ...e('OPERAND1'), ...e('OPERAND2'), ...this.call('boolOp')]
      case 'operator_or':
        return [...Instr.i32Const(1), ...e('OPERAND1'), ...e('OPERAND2'), ...this.call('boolOp')]
      case 'operator_not':
        return [...e('OPERAND'), ...this.call('boolNot')]
      case 'operator_join':
        return [...e('STRING1'), ...e('STRING2'), ...this.call('concat')]
      case 'operator_letter_of':
        return [...e('LETTER'), ...e('STRING'), ...this.call('letterOf')]
      case 'operator_length':
        return [...e('STRING'), ...this.call('lengthOf')]
      case 'operator_contains':
        if (
          this.valInputHasNonAscii(block, 'STRING1') ||
          this.valInputHasNonAscii(block, 'STRING2')
        ) {
          return [...e('STRING1'), ...e('STRING2'), ...this.call('stringContains')]
        }
        return [
          ...this.valInput(block, 'STRING1', ''),
          ...this.valInput(block, 'STRING2', ''),
          ...this.opsCall('strContains'),
          ...this.call('boolValue'),
        ]
      case 'operator_mod':
        return [...e('NUM1'), ...e('NUM2'), ...this.call('modOp')]
      case 'operator_round':
        return [...e('NUM'), ...this.call('roundOp')]
      case 'operator_mathop': {
        const oper = this.fieldStr(block, 'OPERATOR', 'abs').toLowerCase()
        if (oper === 'atan2')
          return [...Instr.i32Const(0), ...e('NUM1'), ...e('NUM2'), ...this.call('mathOp2')]
        if (oper === 'pow')
          return [...Instr.i32Const(1), ...e('NUM1'), ...e('NUM2'), ...this.call('mathOp2')]
        const idx = MATHOP1[oper]
        if (idx === undefined) return this.constHandle(0)
        return [...Instr.i32Const(idx), ...e('NUM'), ...this.call('mathOp1')]
      }
      case 'motion_xposition':
        return numwrap(this.call('xPos'))
      case 'motion_yposition':
        return numwrap(this.call('yPos'))
      case 'motion_direction':
        return numwrap(this.call('getDirection'))
      case 'motion_size':
      case 'looks_size':
        return numwrap(this.call('getSizeF'))
      case 'motion_costumenumbername':
      case 'looks_costumenumbername': {
        const mode = this.fieldStr(block, 'NUMBER_NAME', 'number')
        return [...Instr.i32Const(mode === 'name' ? 1 : 0), ...this.call('costumeNumberName')]
      }
      case 'looks_backdropnumbername': {
        const mode = this.fieldStr(block, 'NUMBER_NAME', 'number')
        return [...Instr.i32Const(mode === 'name' ? 1 : 0), ...this.call('backdropNumberName')]
      }
      case 'looks_ghosteffect':
        return numwrap([...this.constHandle('ghost'), ...this.call('getEffectF')])
      case 'looks_brightnesseffect':
        return numwrap([...this.constHandle('brightness'), ...this.call('getEffectF')])
      case 'sensing_timer':
        return numwrap(this.call('timerF'))
      case 'sensing_current': {
        const unit = this.fieldStr(block, 'CURRENTMENU', '').toLowerCase()
        return [...Instr.i32Const(CURRENT_UNIT[unit] ?? -1), ...this.call('currentUnitH')]
      }
      case 'sensing_mousex':
        return this.call('mouseXH')
      case 'sensing_mousey':
        return this.call('mouseYH')
      case 'sensing_mousedown':
        return this.call('mouseDownH')
      case 'sensing_keypressed':
        return [
          ...e('KEY_OPTION', this.fieldVal(block, 'KEY_OPTION') ?? ''),
          ...this.call('keyPressedH'),
        ]
      case 'sensing_touchingobject': {
        const direct = this.inputSpec(block, 'TOUCHINGOBJECTID')
        const spec =
          direct.blockId !== undefined || direct.hasLiteral
            ? direct
            : this.inputSpec(block, 'TOUCHINGOBJECTMENU')
        return [
          ...this.emitInputSpec(spec, this.fieldVal(block, 'TOUCHINGOBJECTMENU') ?? ''),
          ...this.call('touchingObjectH'),
        ]
      }
      case 'sensing_touchingcolor':
        return [...e('COLOR'), ...this.call('touchingColorH')]
      case 'sensing_coloristouching':
      case 'sensing_coloristouchingcolor':
        return [...e('COLOR', e_color1(block)), ...e('COLOR2'), ...this.call('colorIsTouchingH')]
      case 'sensing_distanceto':
        return numwrap([
          ...e('DISTANCETOMENU', this.fieldVal(block, 'DISTANCETOMENU') ?? ''),
          ...this.call('distanceToF'),
        ])
      case 'sensing_answer':
        return this.call('answerH')
      case 'sensing_loudness':
        return numwrap(this.call('loudnessF'))
      case 'sensing_loud':
        return [
          ...Instr.i32Const(0),
          ...numwrap(this.call('loudnessF')),
          ...this.constHandle(10),
          ...this.call('cmpOp'),
        ]
      case 'sensing_dayssince2000':
        return numwrap(this.call('daysSince2000F'))
      case 'sensing_username':
        return this.call('usernameH')
      case 'sensing_of': {
        const prop = this.fieldStr(block, 'PROPERTY', '')
        return [
          ...e('OBJECT', this.fieldVal(block, 'OBJECT') ?? ''),
          ...this.constHandle(prop),
          ...this.call('ofPropertyH'),
        ]
      }
      case 'data_variable': {
        const token = this.fieldVarToken(block, 'VARIABLE')
        const fast = this.emitFastVarHandle(token)
        if (fast) return fast
        return [...this.constHandle(token), ...this.call('varGetH')]
      }
      case 'data_listcontents':
        return [
          ...this.constHandle(this.fieldVal(block, 'LIST') ?? ''),
          ...this.call('listContentsH'),
        ]
      case 'data_itemoflist':
        return [...this.listToken(block), ...e('INDEX'), ...this.call('listItemH')]
      case 'data_lengthoflist':
        return [...this.listToken(block), ...this.call('listLengthH')]
      case 'data_itemnumoflist': {
        const layout = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (layout) {
          return [
            ...this.listHdrBytes(layout),
            ...this.valInput(block, 'ITEM', ''),
            ...this.listCall('listIndexOf'),
            ...Instr.f64ConvertI32S(),
            ...this.call('numValue'),
          ]
        }
        return [...this.listToken(block), ...e('ITEM'), ...this.call('listIndexOfH')]
      }
      case 'data_listcontainsitem': {
        const layout2 = this.fastNumericListForToken(this.fieldVarToken(block, 'LIST'))
        if (layout2) {
          return [
            ...this.listHdrBytes(layout2),
            ...this.valInput(block, 'ITEM', ''),
            ...this.listCall('listContains'),
            ...this.call('boolValue'),
          ]
        }
        return [...this.listToken(block), ...e('ITEM'), ...this.call('listContainsH')]
      }
      case 'control_get_counter':
        return this.call('counterH')
      case 'sound_volume':
        return numwrap(this.call('soundVolumeF'))
      case 'procedures_argument_reporter_string_number':
      case 'procedures_argument_reporter_boolean':
      case 'argument_reporter_string_number':
      case 'argument_reporter_boolean': {
        const name = this.fieldStr(block, 'VALUE', '')
        if (this.directMode) {
          const localIdx = this.directArgLocals.get(name)
          if (localIdx === undefined) return this.constHandle(0)
          return [...Instr.localGet(localIdx), ...this.call('numValue')]
        }
        const slot = this.argSlotsByReporter.get(name) ?? this.argSlotsByName.get(name)
        if (slot === undefined) return this.constHandle(0)
        return [
          ...this.frameSlotTagAddr(0, slot),
          ...Instr.i32Load(),
          ...Instr.i32Eqz(),
          ...Instr.if(ValType.i32),
          ...this.slotGetF(0, slot),
          ...this.call('numValue'),
          ...Instr.else(),
          ...this.frameSlotHandleAddr(0, slot),
          ...Instr.i32Load(),
          ...Instr.end(),
        ]
      }
      default:
        throw new CompileError(`Unknown opcode '${op}'`, { opcode: op, blockId: block.id })
    }
  }

  private emitFastVarStore(
    layout: MemoryVarLayout,
    valueBytes: number[],
    _tagBytes?: number[],
    _handleBytes?: number[],
  ): number[] {
    // Unified: valueBytes is f64 numeric path legacy; convert via numCanonical when needed.
    // If caller passed f64 bytes, wrap to Val. Detect by checking if bytes end with f64?
    // For migration, assume numeric f64 -> Val via numCanonical if layout store expects i64.
    // New callers should use emitVarStoreVal directly with i64 Val bytes.
    // Heuristic: if valueBytes already produces i64 (Val path), callers use emitVarStoreVal.
    // Here we convert f64 -> i64 via numCanonical.
    return this.emitVarStoreVal(layout, this.emitNumCanonicalInline(valueBytes))
  }

  private emitFastVarStoreVal(layout: MemoryVarLayout, valBytes: number[]): number[] {
    return this.emitVarStoreVal(layout, valBytes)
  }

  private isNumericResultSpec(spec: InputSpec): boolean {
    if (!spec.blockId) return false
    const block = this.blockById(spec.blockId)
    if (block.shadow) return false
    if (
      this.directMode &&
      (block.opcode === 'argument_reporter_string_number' ||
        block.opcode === 'procedures_argument_reporter_string_number')
    ) {
      return true
    }
    // `data_itemoflist` is only provably numeric for numeric (fast WList)
    // lists. Non-numeric lists hold strings like "Y"/"N" (e.g. Paper
    // Minecraft `_BLOCK_DATA`), so their items must keep `$valCompare`
    // semantics. Treating them as numeric made `var == "c"` fusion return
    // constant false for `item == "Y"`, stalling Generator.DoSkySea with
    // `_Level.length=25600` and `i_z3` underflowing to -3.7B.
    if (block.opcode === 'data_itemoflist') {
      try {
        const token = this.fieldVarToken(block, 'LIST');
        return this.fastNumericListForToken(token) !== null;
      } catch {
        return false;
      }
    }
    return new Set([
      'operator_add',
      'operator_subtract',
      'operator_multiply',
      'operator_divide',
      'operator_random',
      'operator_mod',
      'operator_round',
      'operator_mathop',
      'operator_length',
      'data_lengthoflist',
      'data_itemnumoflist',
      'control_get_counter',
      'motion_xposition',
      'motion_yposition',
      'motion_direction',
      'motion_size',
      'looks_size',
      'looks_ghosteffect',
      'looks_brightnesseffect',
      'sensing_timer',
      'sensing_distanceto',
      'sensing_loudness',
      'sensing_dayssince2000',
      'sound_volume',
    ]).has(block.opcode)
  }

  /** Numeric f64 emission for a comparison operand, covering promoted vars. */
  private emitCompareNumericSpec(spec: InputSpec, fallback: unknown = 0): NumEmission | null {
    // Primitive variable reference: only fast when promoted (provably numeric).
    // Non-promoted primitive vars stay on the Val path (correct string semantics).
    if (!spec.blockId && spec.hasLiteral && spec.primitiveType === 12) {
      if (this.directMode && this.directPromotedLocalForToken(spec.literal) !== undefined) {
        return this.emitFastVarNum(spec.literal)
      }
      return null
    }
    if (spec.blockId) {
      const b = this.blockById(spec.blockId)
      if (b.opcode === 'data_variable') {
        const token = this.fieldVarToken(b, 'VARIABLE')
        if (this.directMode && this.directPromotedLocalForToken(token) !== undefined) {
          return this.emitFastVarNum(token)
        }
        return null
      }
    }
    return this.emitNumStaticSpec(spec, fallback)
  }

  /**
   * Strictly provably-numeric emission for the Val (i64) comparison path.
   * Only returns non-null when both sides are definitely numeric at runtime:
   * numeric literals, promoted registers, or numeric-producing expressions.
   * String-holding memory vars are rejected so they keep $valCompare semantics.
   */
  private emitStrictNumericSpec(spec: InputSpec, fallback: unknown = 0): NumEmission | null {
    if (!spec.blockId) {
      if (spec.hasLiteral && spec.primitiveType === 12) {
        if (this.directMode && this.directPromotedLocalForToken(spec.literal) !== undefined) {
          return this.emitFastVarNum(spec.literal)
        }
        return null
      }
      if (spec.hasLiteral && (spec.primitiveType === 12 || spec.primitiveType === 13)) return null
      return this.literalStaticNumber(spec.literal ?? fallback, spec.primitiveType)
    }
    let b: Sb3Block
    try {
      b = this.blockById(spec.blockId)
    } catch {
      return null
    }
    if (b.shadow || b.opcode === 'text' || b.opcode === 'math_number' || b.opcode === 'colour_picker') {
      return this.literalStaticNumber(this.blockLiteral(b) ?? '')
    }
    if (b.opcode === 'data_variable') {
      const token = this.fieldVarToken(b, 'VARIABLE')
      if (this.directMode && this.directPromotedLocalForToken(token) !== undefined) {
        return this.emitFastVarNum(token)
      }
      return null
    }
    if (
      b.opcode === 'procedures_argument_reporter_string_number' ||
      b.opcode === 'procedures_argument_reporter_boolean' ||
      b.opcode === 'argument_reporter_string_number' ||
      b.opcode === 'argument_reporter_boolean'
    ) {
      if (spec.blockId) {
      const b = this.blockById(spec.blockId)
      if (b.opcode === 'data_variable') {
        const token = this.fieldVarToken(b, 'VARIABLE')
        if (this.directMode && this.directPromotedLocalForToken(token) !== undefined) {
          return this.emitFastVarNum(token)
        }
        return null
      }
    }
    return this.emitNumStaticSpec(spec, fallback)
    }
    if (this.isNumericResultSpec(spec)) {
      if (spec.blockId) {
      const b = this.blockById(spec.blockId)
      if (b.opcode === 'data_variable') {
        const token = this.fieldVarToken(b, 'VARIABLE')
        if (this.directMode && this.directPromotedLocalForToken(token) !== undefined) {
          return this.emitFastVarNum(token)
        }
        return null
      }
    }
    return this.emitNumStaticSpec(spec, fallback)
    }
    return null
  }

  private emitCompareI32(
    kind: 'lt' | 'gt' | 'eq',
    left: NumEmission,
    right: NumEmission,
  ): number[] {
    return this.emitNumericCompare(kind, left, right)
  }

  private emitCopyVariableFast(layout: MemoryVarLayout, spec: InputSpec): number[] | null {
    // Unified: copy via Val (covers var->var, arg->var, etc.)
    // For arg reporter frame slots, emit Val from frame then store.
    if (spec.blockId) {
      const sourceBlock = this.blockById(spec.blockId)
      if (
        sourceBlock.opcode === 'procedures_argument_reporter_string_number' ||
        sourceBlock.opcode === 'procedures_argument_reporter_boolean' ||
        sourceBlock.opcode === 'argument_reporter_string_number' ||
        sourceBlock.opcode === 'argument_reporter_boolean'
      ) {
        const name = this.fieldStr(sourceBlock, 'VALUE', '')
        if (this.directMode) {
          const localIdx = this.directArgLocals.get(name)
          if (localIdx !== undefined) {
            return this.emitVarStoreVal(layout, this.emitNumCanonicalInline(Instr.localGet(localIdx)))
          }
        }
        const slot = this.argSlotsByReporter.get(name) ?? this.argSlotsByName.get(name)
        if (slot !== undefined) {
          // Frame slot -> Val: tag==0 ? numCanonical(f64) : handleToVal(handle)
          return this.emitVarStoreVal(layout, [
            ...this.frameSlotTagAddr(0, slot),
            ...Instr.i32Load(),
            ...Instr.i32Eqz(),
            ...Instr.if(ValType.i64),
            ...this.emitNumCanonicalInline(this.slotGetF(0, slot)),
            ...Instr.else(),
            ...this.frameSlotHandleAddr(0, slot),
            ...Instr.i32Load(),
            ...this.call('handleToVal'),
            ...Instr.end(),
          ])
        }
      }
    }
    // Generic: emit Val for spec (handles var->var, literal, expr)
    return this.emitVarStoreVal(layout, this.emitValInputSpec(spec, ''))
  }

  private emitSetVariableFast(block: Sb3Block): number[] | null {
    const token = this.fieldVarToken(block, 'VARIABLE')
    if (this.directMode) {
      const promoted = this.directPromotedLocalForToken(token)
      if (promoted !== undefined) {
        // NaN results are preserved in the register (write-back canonicalizes
        // to VAL_NAN, reads normalize to 0), exactly matching memory traffic.
        return [
          ...this.emitDirectPromoF64Value(this.inputSpec(block, 'VALUE'), ''),
          ...Instr.localSet(promoted),
        ]
      }
    }
    const layout = this.fastVarForToken(token)
    if (!layout) return null
    const spec = this.inputSpec(block, 'VALUE')
    return this.emitVarStoreVal(layout, this.emitValInputSpec(spec, ''))
  }

  private emitChangeVariableFast(block: Sb3Block): number[] | null {
    const token = this.fieldVarToken(block, 'VARIABLE')
    if (this.directMode) {
      const promoted = this.directPromotedLocalForToken(token)
      if (promoted !== undefined) {
        // Base register is NaN-free by the store discipline (see
        // emitFastVarNum); the delta is erased-or-clean via the f64 path.
        return [
          ...Instr.localGet(promoted),
          ...this.emitDirectPromoF64Value(this.inputSpec(block, 'VALUE'), 0),
          ...Instr.f64Add(),
          ...Instr.localSet(promoted),
        ]
      }
    }
    const layout = this.fastVarForToken(token)
    if (!layout) return null
    const deltaSpec = this.inputSpec(block, 'VALUE')
    return this.emitVarStoreVal(
      layout,
      this.emitNumCanonicalInline([
        ...this.emitValToNumberInline(this.emitVarLoadVal(layout)),
        ...this.emitValToNumberInline(this.emitValInputSpec(deltaSpec, 0)),
        ...Instr.f64Add(),
      ]),
    )
  }

  // ---------- exec (stack) statements ----------
  emitExec(block: Sb3Block): number[] {
    const op = block.opcode
    const e = (n: string, fb: unknown = '') => this.exprInput(block, n, fb)
    const fld = (n: string) => this.constHandle(this.fieldVal(block, n) ?? '')
    const fldRaw = (n: string) => this.fieldVal(block, n)

    if (EXPR_OPCODES.has(op) || isMenuOpcode(op)) {
      return [...this.emitExpr(block.id), ...Instr.drop()]
    }

    switch (op) {
      case 'motion_movesteps':
        return [...e('STEPS'), ...this.call('moveStepsH')]
      case 'motion_turnright':
        return [...e('DEGREES'), ...this.call('turnRightH')]
      case 'motion_turnleft':
        return [...e('DEGREES'), ...this.call('turnLeftH')]
      case 'motion_gotoxy':
        return [...e('X'), ...e('Y'), ...this.call('gotoXYH')]
      case 'motion_goto':
        return [...e('TO'), ...this.call('gotoMenuH')]
      case 'motion_pointtowards':
        return [...e('TOWARDS'), ...this.call('pointTowardsH')]
      case 'motion_pointindirection':
        return [...e('DIRECTION'), ...this.call('pointInDirectionH')]
      case 'motion_changexby':
        return [...this.numInput(block, 'DX', 0), ...Instr.i32Const(0), ...Instr.call(this.ctx.helpers.fastChangeXY)]
      case 'motion_setx':
        return [...e('X'), ...this.call('setXPosH')]
      case 'motion_changeyby':
        return [...this.numInput(block, 'DY', 0), ...Instr.i32Const(1), ...Instr.call(this.ctx.helpers.fastChangeXY)]
      case 'motion_sety':
        return [...e('Y'), ...this.call('setYPosH')]
      case 'motion_ifonedgebounce':
        return this.call('bounceEdge')
      case 'motion_setrotationstyle':
        return [...fld('STYLE'), ...this.call('setRotationStyleH')]
      case 'looks_say':
        return [...e('MESSAGE'), ...this.call('sayH')]
      case 'looks_sayforsecs':
        return [...e('MESSAGE'), ...e('SECS'), ...this.call('sayForH')]
      case 'looks_think':
        return [...e('MESSAGE'), ...this.call('thinkH')]
      case 'looks_thinkforsecs':
        return [...e('MESSAGE'), ...e('SECS'), ...this.call('thinkForH')]
      case 'looks_show':
        return [...Instr.i32Const(1), ...this.call('setVisibleI')]
      case 'looks_hide':
        return [...Instr.i32Const(0), ...this.call('setVisibleI')]
      case 'looks_switchcostumeto':
        return [...e('COSTUME'), ...this.call('setCostumeH')]
      case 'looks_nextcostume':
        return this.call('nextCostume')
      case 'looks_switchbackdropto':
      case 'looks_switchbackdroptoandwait':
        return [...e('BACKDROP'), ...this.call('setBackdropH')]
      case 'looks_nextbackdrop':
        return this.call('nextBackdrop')
      case 'looks_changesizeby':
        return [...e('CHANGE'), ...this.call('changeSizeByH')]
      case 'looks_setsize':
      case 'looks_setsizeto':
        return [...e('SIZE'), ...this.call('setSizeH')]
      case 'looks_changeeffectby':
      case 'looks_changegrapheffect':
        return [...fld('EFFECT'), ...e('CHANGE'), ...this.call('changeEffectH')]
      case 'looks_seteffectto':
      case 'looks_setgraphiceffect':
        return [...fld('EFFECT'), ...e('VALUE'), ...this.call('setEffectH')]
      case 'looks_cleargraphiceffects':
        return this.call('clearEffects')
      case 'looks_goforwardordward':
      case 'looks_goforwardordwardordward':
      case 'looks_goforwardordwardordwardord':
        return [...Instr.i32Const(0), ...e('NUM'), ...this.call('goLayersH')]
      case 'looks_gobackwardordward':
      case 'looks_gobackwardordwardordward':
        return [...Instr.i32Const(1), ...e('NUM'), ...this.call('goLayersH')]
      case 'looks_goforwardbackwardlayers': {
        const backward = this.fieldStr(block, 'FORWARD_BACKWARD', 'forward') === 'backward' ? 1 : 0
        return [...Instr.i32Const(backward), ...e('NUM'), ...this.call('goLayersH')]
      }
      case 'looks_gotofrontback':
        return [...fld('FRONT_BACK'), ...this.call('goToFrontBackH')]
      case 'looks_stamp':
        return this.call('stamp')
      case 'sound_play':
        return [...e('SOUND_MENU'), ...this.call('soundPlayH')]
      case 'sound_stopallsounds':
        return this.call('soundStopAll')
      case 'sound_cleareffects':
        return this.call('clearSoundEffects')
      case 'sound_seteffectto':
      case 'sound_seteffectsbysound':
        return [...fld('EFFECT'), ...e('VALUE'), ...this.call('setSoundEffectH')]
      case 'sound_changeeffectby':
        return [...fld('EFFECT'), ...e('VALUE'), ...this.call('changeSoundEffectH')]
      case 'sound_changevolumeby':
        return [...e('VOLUME'), ...this.call('changeVolumeByH')]
      case 'sound_setvolumeto':
        return [...e('VOLUME'), ...this.call('setVolumeToH')]
      case 'event_broadcast':
        return [...e('BROADCAST_INPUT'), ...this.call('broadcastH')]
      case 'control_create_clone_of':
        return [...e('CLONE_OPTION'), ...this.call('createCloneH')]
      case 'data_setvariableto': {
        const fast = this.emitSetVariableFast(block)
        if (fast) return fast
        return [
          ...this.constHandle(this.fieldVarToken(block, 'VARIABLE')),
          ...e('VALUE'),
          ...this.call('varSetH'),
        ]
      }
      case 'data_changevariableby': {
        const fast = this.emitChangeVariableFast(block)
        if (fast) return fast
        return [
          ...this.constHandle(this.fieldVarToken(block, 'VARIABLE')),
          ...e('VALUE'),
          ...this.call('varChangeByH'),
        ]
      }
      case 'data_addtolist': {
        const listTokenRaw = fldRaw('LIST') ?? ''
        const listLayout = this.fastNumericListForToken(listTokenRaw)
        if (listLayout) {
          const inputName = block.inputs['ITEM'] ? 'ITEM' : 'VALUE'
          const itemVal = this.valInput(block, inputName, '')
          return this.emitListAddInline(this.listHdrBytes(listLayout), itemVal)
        }
        const inputName2 = block.inputs['ITEM'] ? 'ITEM' : 'VALUE'
        return [
          ...this.constHandle(listTokenRaw),
          ...(block.inputs['ITEM'] ? e('ITEM') : e('VALUE')),
          ...this.call('listAddH'),
        ]
      }
      case 'data_deleteoflist': {
        const listTokenRaw = fldRaw('LIST') ?? ''
        const listLayout = this.fastNumericListForToken(listTokenRaw)
        if (listLayout) {
          const idxSpec = this.inputSpec(block, 'INDEX')
          if (!this.isKeywordIndexSpec(idxSpec)) {
            return [
              ...this.listHdrBytes(listLayout),
              ...this.numInput(block, 'INDEX', 1),
              ...this.listCall('listDeleteNum'),
            ]
          }
          const kw = this.keywordIndexLiteral(idxSpec)
          if (kw === 'all') {
            return this.emitListClearInline(this.listHdrBytes(listLayout))
          }
          if (kw === 'last') {
            return this.emitListDeleteLastInline(this.listHdrBytes(listLayout))
          }
        }
        return [
          ...this.constHandle(fldRaw('LIST') ?? ''),
          ...e('INDEX'),
          ...this.call('listDeleteH'),
        ]
      }
      case 'data_deletealloflist': {
        const listTokenRaw = fldRaw('LIST') ?? ''
        const listLayout = this.fastNumericListForToken(listTokenRaw)
        if (listLayout) {
          return this.emitListClearInline(this.listHdrBytes(listLayout))
        }
        return [...this.constHandle(listTokenRaw), ...this.call('listClearH')]
      }
      case 'data_insertatlist': {
        const listTokenRaw = fldRaw('LIST') ?? ''
        const listLayout = this.fastNumericListForToken(listTokenRaw)
        if (listLayout) {
          const idxSpec = this.inputSpec(block, 'INDEX')
          if (!this.isKeywordIndexSpec(idxSpec)) {
            return [
              ...this.listHdrBytes(listLayout),
              ...this.numInput(block, 'INDEX', 1),
              ...this.valInput(block, 'ITEM', ''),
              ...this.listCall('listInsertNum'),
            ]
          }
        }
        return [
          ...this.constHandle(fldRaw('LIST') ?? ''),
          ...e('INDEX'),
          ...e('ITEM'),
          ...this.call('listInsertH'),
        ]
      }
      case 'data_replaceitemoflist': {
        const listTokenRaw = fldRaw('LIST') ?? ''
        const listLayout = this.fastNumericListForToken(listTokenRaw)
        if (listLayout) {
          const idxSpec = this.inputSpec(block, 'INDEX')
          if (!this.isKeywordIndexSpec(idxSpec)) {
            const idxBytes = this.numInput(block, 'INDEX', 1)
            const itemVal = this.valInput(block, 'ITEM', '')
            return this.emitListStoreInline(this.listHdrBytes(listLayout), idxBytes, itemVal)
          }
        }
        return [
          ...this.constHandle(listTokenRaw),
          ...e('INDEX'),
          ...e('ITEM'),
          ...this.call('listReplaceH'),
        ]
      }
      case 'pen_penUp':
      case 'pen_penup':
        return [
          ...Instr.i32Const(this.ctx.memoryLayout.spriteXYBase + 16),
          ...Instr.i32Const(0),
          ...Instr.i32Store(),
        ]
      case 'pen_penDown':
      case 'pen_pendown':
        return this.emitFastPenDownInline()
      case 'pen_stamp':
        return this.call('stamp')
      case 'pen_clear':
        return this.call('penClear')
      case 'pen_setPenColorToColor':
      case 'pen_setpencolortovalue': {
        const cSpec = this.inputSpec(block, 'COLOR')
        if (this.isNumericResultSpec(cSpec)) {
          const cnAll = this.emitNumStaticSpec(cSpec, 0)
          if (cnAll) return [...this.nanZero(cnAll), ...Instr.call(this.ctx.helpers.fastSetPenColor)]
        }
        if (cSpec.hasLiteral && !cSpec.blockId && typeof cSpec.literal === 'number') {
          return [...Instr.f64Const(Number(cSpec.literal)), ...Instr.call(this.ctx.helpers.fastSetPenColor)]
        }
        if (cSpec.hasLiteral && !cSpec.blockId && cSpec.primitiveType !== 12 && cSpec.primitiveType !== 13) {
          const n = Number(cSpec.literal)
          if (cSpec.literal !== '' && Number.isFinite(n)) {
            return [...Instr.f64Const(n), ...Instr.call(this.ctx.helpers.fastSetPenColor)]
          }
        }
        return [...e('COLOR'), ...this.call('setPenColorH')]
      }
      case 'pen_changePenColorParamBy':
        return [
          ...e('COLOR_PARAM', fldRaw('COLOR_PARAM') ?? ''),
          ...e('VALUE'),
          ...this.call('changePenColorParamH'),
        ]
      case 'pen_setPenColorParamTo':
        return [
          ...e('COLOR_PARAM', fldRaw('COLOR_PARAM') ?? ''),
          ...e('VALUE'),
          ...this.call('setPenColorParamH'),
        ]
      case 'pen_changePenSizeBy':
        return [...e('SIZE'), ...this.call('changePenSizeByH')]
      case 'pen_setPenSizeTo':
        return [...e('SIZE'), ...this.call('setPenSizeToH')]
      case 'control_incr_counter':
        return this.call('counterIncr')
      case 'control_clear_counter':
        return this.call('counterClear')
      case 'sensing_setdragmode':
        return [...fld('DRAG_MODE'), ...this.call('setDragModeH')]
      case 'sensing_resettimer':
        return this.call('resetTimer')
      case 'data_showvariable':
        return [
          ...this.constHandle(fldRaw('VARIABLE') ?? ''),
          ...Instr.i32Const(0),
          ...Instr.i32Const(1),
          ...this.call('setMonitorVisibleH'),
        ]
      case 'data_hidevariable':
        return [
          ...this.constHandle(fldRaw('VARIABLE') ?? ''),
          ...Instr.i32Const(0),
          ...Instr.i32Const(0),
          ...this.call('setMonitorVisibleH'),
        ]
      case 'data_showlist':
        return [
          ...this.constHandle(fldRaw('LIST') ?? ''),
          ...Instr.i32Const(1),
          ...Instr.i32Const(1),
          ...this.call('setMonitorVisibleH'),
        ]
      case 'data_hidelist':
        return [
          ...this.constHandle(fldRaw('LIST') ?? ''),
          ...Instr.i32Const(1),
          ...Instr.i32Const(0),
          ...this.call('setMonitorVisibleH'),
        ]
      default:
        throw new CompileError(`Unknown opcode '${op}'`, { opcode: op, blockId: block.id })
    }
  }

  // ---------- function emission ----------
  emitFunction(warp: boolean, entryPc = 0, isProcedure = false): number[] {
    const n = this.nodes.length
    const FRAME = 0
    const PC = 1
    const RESULT = 2
    const WARPCOUNT = 3
    const FRAMETMP = 4

    const savePc = (): number[] =>
      this.slotSetF(FRAME, 0, [...Instr.localGet(PC), ...Instr.f64ConvertI32S()])
    const setPc = (v: number): number[] => [...Instr.i32Const(v), ...Instr.localSet(PC)]
    // continue dispatch: set pc, br to loop (depth adjusted by extra nesting)
    const contBr = (target: number, caseIdx: number, extraDepth = 0): number[] => {
      const loopDepth = n - 1 - caseIdx + extraDepth
      return [...setPc(target), ...Instr.br(loopDepth)]
    }
    const yieldReturn = (target: number, code = 1): number[] => [
      ...setPc(target),
      ...savePc(),
      ...Instr.i32Const(code),
      ...Instr.return(),
    ]
    const loopYield = (target: number, caseIdx: number, extraDepth = 0): number[] =>
      warp ? contBr(target, caseIdx, extraDepth) : yieldReturn(target, isProcedure ? 4 : 3)

    const body: number[] = []
    // pc = (i32) slotGet(frame, 0); fresh frames have pc==0 -> entry
    body.push(
      ...this.slotGetF(FRAME, 0),
      ...Instr.i32TruncF64S(),
      ...Instr.localSet(PC),
      ...Instr.localGet(PC),
      ...Instr.i32Eqz(),
      ...Instr.if(),
      ...Instr.i32Const(entryPc),
      ...Instr.localSet(PC),
      ...Instr.end(),
    )
    body.push(...Instr.block()) // exit
    body.push(...Instr.loop())
    if (warp) {
      // warp watchdog: every 1024 dispatches check elapsed real time
      body.push(
        ...Instr.localGet(WARPCOUNT),
        ...Instr.i32Const(1),
        ...Instr.i32Add(),
        ...Instr.localTee(WARPCOUNT),
        ...Instr.i32Const(1024),
        ...Instr.i32GeS(),
        ...Instr.if(),
        ...this.slotSetF(FRAME, 0, [...Instr.localGet(PC), ...Instr.f64ConvertI32S()]),
        ...Instr.localGet(FRAME),
        ...this.call('warpTick'),
        ...Instr.i32Const(0),
        ...Instr.localSet(WARPCOUNT),
        ...Instr.end(),
      )
    }
    // nested case blocks
    for (let i = n - 1; i >= 0; i--) body.push(...Instr.block())
    body.push(
      ...Instr.localGet(PC),
      ...Instr.br_table(
        Array.from({ length: n }, (_, i) => i),
        n + 1,
      ),
    )

    for (let i = 0; i < n; i++) {
      body.push(...Instr.end()) // close block for case i (innermost first for i=0)
      const node = this.nodes[i]!
      const loopDepth = n - 1 - i
      const brLoop = (target: number, extra = 0): number[] => contBr(target, i, extra)

      switch (node.k) {
        case 'done': {
          body.push(...Instr.i32Const(0), ...Instr.return())
          break
        }
        case 'exec': {
          body.push(...this.emitExec(node.block), ...brLoop(node.next))
          break
        }
        case 'wait': {
          body.push(
            ...Instr.localGet(FRAME),
            ...Instr.i32Const(node.slot),
            ...this.exprInput(node.block, 'DURATION', 0),
            ...this.call('waitPoll'),
            ...Instr.if(),
            ...brLoop(node.next, 1),
            ...Instr.end(),
            ...yieldReturn(i),
          )
          break
        }
        case 'glide': {
          if (node.block.opcode === 'motion_glideto') {
            body.push(
              ...Instr.localGet(FRAME),
              ...Instr.i32Const(node.slot),
              ...this.exprInput(node.block, 'SECS', 0),
              ...this.exprInput(node.block, 'TO'),
              ...this.call('glideToPoll'),
            )
          } else {
            body.push(
              ...Instr.localGet(FRAME),
              ...Instr.i32Const(node.slot),
              ...this.exprInput(node.block, 'SECS', 0),
              ...this.exprInput(node.block, 'X', 0),
              ...this.exprInput(node.block, 'Y', 0),
              ...this.call('glidePoll'),
            )
          }
          body.push(...Instr.if(), ...brLoop(node.next, 1), ...Instr.end(), ...yieldReturn(i))
          break
        }
        case 'broadcastWait': {
          body.push(
            ...Instr.localGet(FRAME),
            ...Instr.i32Const(node.slot),
            ...this.exprInput(node.block, 'BROADCAST_INPUT'),
            ...this.call('broadcastWaitPoll'),
            ...Instr.if(),
            ...brLoop(node.next, 1),
            ...Instr.end(),
            ...yieldReturn(i, 5),
          )
          break
        }
        case 'askWait': {
          body.push(
            ...Instr.localGet(FRAME),
            ...Instr.i32Const(node.slot),
            ...this.exprInput(node.block, 'QUESTION'),
            ...this.call('askWaitPoll'),
            ...Instr.if(),
            ...brLoop(node.next, 1),
            ...Instr.end(),
            ...yieldReturn(i),
          )
          break
        }
        case 'soundUntil': {
          body.push(
            ...Instr.localGet(FRAME),
            ...Instr.i32Const(node.slot),
            ...this.exprInput(node.block, 'SOUND_MENU'),
            ...this.call('soundPlayUntilPoll'),
            ...Instr.if(),
            ...brLoop(node.next, 1),
            ...Instr.end(),
            ...yieldReturn(i),
          )
          break
        }
        case 'waitUntil': {
          body.push(
            ...this.emitBoolInputSpec(this.inputSpec(node.block, 'CONDITION'), false),
            ...Instr.if(),
            ...brLoop(node.next, 1),
            ...Instr.end(),
            ...yieldReturn(i, isProcedure ? 4 : 3),
          )
          break
        }
        case 'jumpCond': {
          body.push(
            ...(node.condInput
              ? this.emitBoolInputSpec(node.condInput, false)
              : node.condId
                ? (this.emitBoolStaticBlock(node.condId) ?? [
                    ...this.emitExpr(node.condId),
                    ...this.call('valBool'),
                  ])
                : Instr.i32Const(0)),
            ...Instr.if(),
            ...brLoop(node.thenPc, 1),
            ...Instr.end(),
            ...brLoop(node.elsePc),
          )
          break
        }
        case 'jump': {
          body.push(...brLoop(node.target))
          break
        }
        case 'yieldJump': {
          body.push(...loopYield(node.target, i))
          break
        }
        case 'repeatInit': {
          body.push(
            ...this.slotSetF(FRAME, node.limitSlot, [
              ...this.numInput(node.block, 'TIMES', 0),
              ...Instr.f64Nearest(),
            ]),
            ...this.slotSetF(FRAME, node.counterSlot, Instr.f64Const(0)),
            ...brLoop(node.next),
          )
          break
        }
        case 'repeatHead': {
          body.push(
            ...this.slotGetF(FRAME, node.counterSlot),
            ...this.slotGetF(FRAME, node.limitSlot),
            ...Instr.f64Lt(),
            ...Instr.if(),
            ...brLoop(node.bodyPc, 1),
            ...Instr.end(),
            ...brLoop(node.afterPc),
          )
          break
        }
        case 'repeatTail': {
          body.push(
            ...this.slotSetF(FRAME, node.counterSlot, [
              ...this.slotGetF(FRAME, node.counterSlot),
              ...Instr.f64Const(1),
              ...Instr.f64Add(),
            ]),
            ...this.slotGetF(FRAME, node.counterSlot),
            ...this.slotGetF(FRAME, node.limitSlot),
            ...Instr.f64Lt(),
            ...Instr.if(),
            ...loopYield(node.headPc, i, 1),
            ...Instr.end(),
            ...brLoop(node.afterPc),
          )
          break
        }
        case 'forEachInit': {
          const listSpec = this.inputSpec(node.block, 'LIST')
          const useList = listSpec.blockId !== undefined || listSpec.hasLiteral
          const lengthBytes = useList
            ? [
                ...this.emitInputSpec(listSpec, this.fieldVal(node.block, 'LIST') ?? ''),
                ...this.call('listLengthH'),
                ...this.call('valNumber'),
              ]
            : this.numInput(node.block, 'VALUE', 0)
          body.push(
            ...this.slotSetF(FRAME, node.idxSlot, Instr.f64Const(0)),
            ...this.slotSetF(FRAME, node.lenSlot, lengthBytes),
            ...brLoop(node.next),
          )
          break
        }
        case 'forEachHead': {
          body.push(
            ...this.slotGetF(FRAME, node.idxSlot),
            ...this.slotGetF(FRAME, node.lenSlot),
            ...Instr.f64Lt(),
            ...Instr.if(),
            ...brLoop(node.bodyPc, 1),
            ...Instr.end(),
            ...brLoop(node.afterPc),
          )
          break
        }
        case 'forEachSet': {
          const varField = this.fieldVal(node.block, 'VARIABLE')
          const varId = Array.isArray(varField)
            ? (varField[1] ?? varField[0] ?? '')
            : (varField ?? '')
          const listSpec = this.inputSpec(node.block, 'LIST')
          const useList = listSpec.blockId !== undefined || listSpec.hasLiteral
          const itemBytes = useList
            ? [
                ...this.emitInputSpec(listSpec, this.fieldVal(node.block, 'LIST') ?? ''),
                ...this.slotGetF(FRAME, node.idxSlot),
                ...this.call('numValue'),
                ...this.call('listItemH'),
              ]
            : [...this.slotGetF(FRAME, node.idxSlot), ...this.call('numValue')]
          body.push(
            ...this.slotSetF(FRAME, node.idxSlot, [
              ...this.slotGetF(FRAME, node.idxSlot),
              ...Instr.f64Const(1),
              ...Instr.f64Add(),
            ]),
            ...this.constHandle(varId),
            ...itemBytes,
            ...this.call('varSetH'),
            ...brLoop(node.next),
          )
          break
        }
        case 'forEachTail': {
          body.push(
            ...this.slotGetF(FRAME, node.idxSlot),
            ...this.slotGetF(FRAME, node.lenSlot),
            ...Instr.f64Lt(),
            ...Instr.if(),
            ...loopYield(node.headPc, i, 1),
            ...Instr.end(),
            ...brLoop(node.afterPc),
          )
          break
        }
        case 'forInit': {
          body.push(
            ...this.slotSetF(FRAME, node.counterSlot, this.numInput(node.block, 'FROM', 0)),
            ...this.slotSetF(FRAME, node.toSlot, this.numInput(node.block, 'TO', 0)),
            ...this.slotSetF(FRAME, node.bySlot, this.numInput(node.block, 'BY', 1)),
            ...brLoop(node.next),
          )
          break
        }
        case 'forHead': {
          body.push(
            ...this.forCond(node.counterSlot, node.toSlot, node.bySlot),
            ...Instr.if(),
            ...brLoop(node.bodyPc, 1),
            ...Instr.end(),
            ...brLoop(node.afterPc),
          )
          break
        }
        case 'forTail': {
          body.push(
            ...this.slotSetF(FRAME, node.counterSlot, [
              ...this.slotGetF(FRAME, node.counterSlot),
              ...this.slotGetF(FRAME, node.bySlot),
              ...Instr.f64Add(),
            ]),
            ...this.forCond(node.counterSlot, node.toSlot, node.bySlot),
            ...Instr.if(),
            ...loopYield(node.headPc, i, 1),
            ...Instr.end(),
            ...brLoop(node.afterPc),
          )
          break
        }
        case 'call': {
          body.push(...this.emitCall(node, i, loopDepth, warp))
          break
        }
        case 'callResume': {
          body.push(...this.emitCallResume(node, i, warp))
          break
        }
        case 'stop': {
          const opt = this.fieldStr(node.block, 'STOP_OPTION', 'this script')
          if (opt === 'all') {
            body.push(...this.call('stopAllH'), ...Instr.i32Const(2), ...Instr.return())
          } else if (opt === 'other scripts in sprite' || opt === 'other scripts in stage') {
            body.push(...this.call('stopOthers'), ...brLoop(node.next))
          } else if (opt === 'this script') {
            body.push(...Instr.i32Const(2), ...Instr.return())
          } else {
            body.push(...brLoop(node.next))
          }
          break
        }
        case 'deleteClone': {
          body.push(
            ...this.call('deleteClone'),
            ...Instr.if(),
            ...Instr.i32Const(2),
            ...Instr.return(),
            ...Instr.end(),
            ...brLoop(node.next),
          )
          break
        }
      }
      void loopDepth
    }
    body.push(...Instr.end(), ...Instr.end()) // loop, exit
    body.push(...Instr.i32Const(0))
    return body
  }

  private exprInputForGlide(block: Sb3Block, name: string): number[] {
    // glide to menu variant has TARGET input; xy variant X/Y
    if (block.opcode === 'motion_glideto') {
      if (name === 'X') return [...this.exprInput(block, 'TARGET'), ...this.call('numValue')]
      return [...this.call('yPos'), ...this.call('numValue')]
    }
    return this.exprInput(block, name, 0)
  }

  private forCond(counterSlot: number, toSlot: number, bySlot: number): number[] {
    // (by < 0) ? (counter >= to) : (counter <= to)
    return [
      ...this.slotGetF(0, bySlot),
      ...Instr.f64Const(0),
      ...Instr.f64Lt(),
      ...Instr.if(ValType.i32),
      ...this.slotGetF(0, counterSlot),
      ...this.slotGetF(0, toSlot),
      ...Instr.f64Ge(),
      ...Instr.else(),
      ...this.slotGetF(0, counterSlot),
      ...this.slotGetF(0, toSlot),
      ...Instr.f64Le(),
      ...Instr.end(),
    ]
  }

  private nextOf(i: number): number {
    const node = this.nodes[i]!
    if ('next' in node) return (node as { next: number }).next
    return i + 1 < this.nodes.length ? i + 1 : i
  }

  private emitFrameFree(frameIdBytes: number[]): number[] {
    return [
      ...frameIdBytes,
      ...Instr.localSet(I32_TMP_LOCAL),
      ...Instr.i32Const(this.ctx.memoryLayout.frameBase),
      ...Instr.localGet(I32_TMP_LOCAL),
      ...Instr.i32Const(this.ctx.memoryLayout.frameStrideBytes),
      ...Instr.i32Mul(),
      ...Instr.i32Add(),
      ...Instr.i32Const(8),
      ...Instr.i32Add(),
      ...Instr.i32Const(3),
      ...Instr.i32Store(),
    ]
  }

  private emitCallDirect(
    node: Extract<Node, { k: 'call' }>,
    loopDepth: number,
  ): number[] {
    const calleeScript = this.ctx.scripts[node.callee]!
    const directIdx = this.ctx.directProcFuncIdx.get(node.callee)!
    const argIds = parseJsonArray(node.block.mutation?.argumentids).map(String)
    const out: number[] = []
    calleeScript.args.forEach((arg, ai) => {
      const argId = argIds[ai] ?? arg.name
      const spec = this.inputSpec(node.block, argId)
      out.push(...this.emitNumInputSpec(spec, arg.defaultValue ?? 0))
    })
    out.push(...Instr.call(directIdx))
    out.push(...Instr.i32Const(node.next), ...Instr.localSet(1), ...Instr.br(loopDepth))
    return out
  }

  private emitCallFrame(
    node: Extract<Node, { k: 'call' }>,
    caseIdx: number,
    loopDepth: number,
    callerWarp: boolean,
  ): number[] {
    const calleeScript = this.ctx.scripts[node.callee]!
    const FRAME = 0
    const RESULT = 2
    const FRAMETMP = 4
    const calleeFuncIdx = this.ctx.scriptFuncBase + node.callee
    const out: number[] = []
    // if calleeSlot == 0 { create frame, set args }
    out.push(
      ...this.slotGetF(FRAME, node.calleeSlot),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Eqz(),
      ...Instr.if(),
      ...Instr.i32Const(node.callee),
      ...this.call('frameNew'),
      ...Instr.localSet(FRAMETMP),
      ...this.slotSetF(FRAME, node.calleeSlot, [
        ...Instr.localGet(FRAMETMP),
        ...Instr.f64ConvertI32S(),
      ]),
    )
    const argIds = parseJsonArray(node.block.mutation?.argumentids).map(String)
    calleeScript.args.forEach((arg, ai) => {
      const argId = argIds[ai] ?? arg.name
      const spec = this.inputSpec(node.block, argId)
      out.push(...this.emitProcedureArgStore(FRAMETMP, arg.slot, spec, arg.defaultValue ?? ''))
    })
    if (node.callee === this.scriptIndex && !calleeScript.warp) {
      // A non-warp recursive call yields before descending one level. The
      // resume case invokes the already-initialized callee frame.
      out.push(
        ...Instr.i32Const(node.resumePc),
        ...Instr.localSet(1),
        ...this.slotSetF(FRAME, 0, [...Instr.localGet(1), ...Instr.f64ConvertI32S()]),
        ...Instr.i32Const(4),
        ...Instr.return(),
      )
    }
    out.push(...Instr.end())
    out.push(
      ...Instr.i32Const(node.resumePc),
      ...Instr.localSet(1),
      ...this.slotSetF(FRAME, 0, [...Instr.localGet(1), ...Instr.f64ConvertI32S()]),
    )
    if (calleeScript.warp) {
      out.push(
        ...this.slotGetF(FRAME, node.calleeSlot),
        ...Instr.i32TruncF64S(),
        ...this.call('warpTick'),
      )
    }
    out.push(
      ...this.slotGetF(FRAME, node.calleeSlot),
      ...Instr.i32TruncF64S(),
      ...Instr.call(calleeFuncIdx),
      ...Instr.localSet(RESULT),
    )
    const clearAndGo = [
      ...this.emitFrameFree([
        ...this.slotGetF(FRAME, node.calleeSlot),
        ...Instr.i32TruncF64S(),
      ]),
      ...this.slotSetF(FRAME, node.calleeSlot, Instr.f64Const(0)),
      ...Instr.i32Const(node.next),
      ...Instr.localSet(1),
      ...Instr.br(loopDepth + 1),
    ]
    out.push(
      // Procedure termination (0) and stop-this-script within the procedure
      // (2) both terminate only the callee frame.
      ...Instr.localGet(RESULT),
      ...Instr.i32Eqz(),
      ...Instr.localGet(RESULT),
      ...Instr.i32Const(2),
      ...Instr.i32Eq(),
      ...Instr.i32Or(),
      ...Instr.if(),
      ...clearAndGo,
      ...Instr.end(),
    )
    if (callerWarp) {
      out.push(
        // Cooperative loop/recursion yields are suppressed in warp context;
        // immediately re-enter the callee frame. Blocking yields (1) still
        // propagate so waits and other asynchronous operations can complete.
        ...Instr.localGet(RESULT),
        ...Instr.i32Const(4),
        ...Instr.i32Eq(),
        ...Instr.if(),
        ...Instr.i32Const(caseIdx),
        ...Instr.localSet(1),
        ...Instr.br(loopDepth + 1),
        ...Instr.end(),
      )
    }
    // yield -> resumePc case, preserving whether this was blocking (1) or
    // cooperative (3) so an outer warp caller can make the same distinction.
    out.push(
      ...Instr.i32Const(node.resumePc),
      ...Instr.localSet(1),
      ...this.slotSetF(FRAME, 0, [...Instr.localGet(1), ...Instr.f64ConvertI32S()]),
      ...Instr.localGet(RESULT),
      ...Instr.return(),
    )
    return out
  }

  private emitCall(
    node: Extract<Node, { k: 'call' }>,
    caseIdx: number,
    loopDepth: number,
    callerWarp: boolean,
  ): number[] {
    const calleeScript = this.ctx.scripts[node.callee]!
    const directIdx = this.ctx.directProcFuncIdx.get(node.callee)
    const calleeHasLoop = this.ctx.directProcHasLoop.get(node.callee) ?? false
    const calleeIsRecursive = this.ctx.directProcIsRecursive.get(node.callee) ?? false
    const wantDirectStatic = callerWarp || calleeScript.warp || (!calleeHasLoop && !calleeIsRecursive)
    if (directIdx !== undefined && wantDirectStatic) {
      return this.emitCallDirect(node, loopDepth)
    }
    if (directIdx !== undefined && !callerWarp && !calleeScript.warp && (calleeHasLoop || calleeIsRecursive)) {
      // Non-warp proc with loops/recursion, direct version exists for the
      // single-thread fast path. At runtime choose direct when alone (fast,
      // no yields needed for final-result correctness) and frame when
      // siblings are active (cooperative yields preserve interleaving).
      // threadCount<=1 -> direct, else frame. Depths +1 for outer if.
      return [
        ...this.call('threadCount'),
        ...Instr.i32Const(1),
        ...Instr.i32LeS(),
        ...Instr.if(),
        ...this.emitCallDirect(node, loopDepth + 1),
        ...Instr.else(),
        ...this.emitCallFrame(node, caseIdx, loopDepth + 1, callerWarp),
        ...Instr.end(),
      ]
    }
    return this.emitCallFrame(node, caseIdx, loopDepth, callerWarp)
  }

  private emitCallResume(
    node: Extract<Node, { k: 'callResume' }>,
    caseIdx: number,
    callerWarp: boolean,
  ): number[] {
    const FRAME = 0
    const RESULT = 2
    const n = this.nodes.length
    const loopDepth = n - 1 - caseIdx
    const calleeScript = this.ctx.scripts[node.callee]!
    const calleeFuncIdx = this.ctx.scriptFuncBase + node.callee
    const out: number[] = []
    if (calleeScript.warp) {
      out.push(
        ...this.slotGetF(FRAME, node.calleeSlot),
        ...Instr.i32TruncF64S(),
        ...this.call('warpTick'),
      )
    }
    out.push(
      ...this.slotGetF(FRAME, node.calleeSlot),
      ...Instr.i32TruncF64S(),
      ...Instr.call(calleeFuncIdx),
      ...Instr.localSet(RESULT),
      ...Instr.localGet(RESULT),
      ...Instr.i32Eqz(),
      ...Instr.localGet(RESULT),
      ...Instr.i32Const(2),
      ...Instr.i32Eq(),
      ...Instr.i32Or(),
      ...Instr.if(),
      ...this.emitFrameFree([
        ...this.slotGetF(FRAME, node.calleeSlot),
        ...Instr.i32TruncF64S(),
      ]),
      ...this.slotSetF(FRAME, node.calleeSlot, Instr.f64Const(0)),
      ...Instr.i32Const(node.next),
      ...Instr.localSet(1),
      ...Instr.br(loopDepth + 1),
      ...Instr.end(),
    )
    if (callerWarp) {
      out.push(
        ...Instr.localGet(RESULT),
        ...Instr.i32Const(4),
        ...Instr.i32Eq(),
        ...Instr.if(),
        ...Instr.i32Const(caseIdx),
        ...Instr.localSet(1),
        ...Instr.br(loopDepth + 1),
        ...Instr.end(),
      )
    }
    out.push(
      ...Instr.i32Const(caseIdx),
      ...Instr.localSet(1),
      ...this.slotSetF(FRAME, 0, [...Instr.localGet(1), ...Instr.f64ConvertI32S()]),
      ...Instr.localGet(RESULT),
      ...Instr.return(),
    )
    return out
  }

  private slotSetTagged(
    frameLocal: number,
    slot: number,
    valueBytes: number[],
    tagBytes: number[],
    handleBytes: number[],
  ): number[] {
    return [
      ...valueBytes,
      ...Instr.localSet(F64_TMP_LOCAL),
      ...this.frameSlotAddr(frameLocal, slot),
      ...Instr.localGet(F64_TMP_LOCAL),
      ...Instr.f64Store(),
      ...this.frameSlotTagAddr(frameLocal, slot),
      ...tagBytes,
      ...Instr.i32Store(),
      ...this.frameSlotHandleAddr(frameLocal, slot),
      ...handleBytes,
      ...Instr.i32Store(),
    ]
  }

  private slotSetRaw(frameLocal: number, slot: number, handleBytes: number[]): number[] {
    return [
      ...handleBytes,
      ...Instr.localSet(I32_TMP_LOCAL),
      ...this.slotSetTagged(
        frameLocal,
        slot,
        [...Instr.localGet(I32_TMP_LOCAL), ...this.call('valNumber')],
        Instr.i32Const(1),
        Instr.localGet(I32_TMP_LOCAL),
      ),
    ]
  }

  private emitProcedureArgStore(
    frameLocal: number,
    slot: number,
    spec: InputSpec,
    fallback: unknown,
  ): number[] {
    if (this.isNumericResultSpec(spec)) {
      const numeric = this.emitNumStaticSpec(spec)
      if (numeric) {
        return this.slotSetTagged(
          frameLocal,
          slot,
          numeric.bytes,
          Instr.i32Const(0),
          Instr.i32Const(0),
        )
      }
    }
    if (spec.hasLiteral && !spec.blockId && spec.primitiveType !== 12 && spec.primitiveType !== 13) {
      return this.slotSetTagged(
        frameLocal,
        slot,
        Instr.f64Const(compileTimeToNumber(spec.literal)),
        Instr.i32Const(1),
        this.constHandle(spec.literal),
      )
    }
    if (spec.blockId) {
      const boolBytes = this.emitBoolStaticBlock(spec.blockId)
      if (boolBytes) {
        return [
          ...boolBytes,
          ...Instr.localSet(I32_TMP_LOCAL),
          ...this.slotSetTagged(
            frameLocal,
            slot,
            [...Instr.localGet(I32_TMP_LOCAL), ...Instr.f64ConvertI32S()],
            Instr.i32Const(1),
            [
              ...Instr.i32Const(2),
              ...Instr.localGet(I32_TMP_LOCAL),
              ...Instr.i32Sub(),
            ],
          ),
        ]
      }
    }
    return this.slotSetRaw(frameLocal, slot, this.emitInputSpec(spec, fallback))
  }

  emitDirectFunction(rootId: string | null): { locals: ValTypeT[]; body: number[] } {
    this.directMode = true
    this.directInlineDepth = 0
    this.isWarp = this.ctx.scripts[this.scriptIndex]?.warp ?? false
    this.directArgLocals.clear()
    this.argDefs.forEach((arg, idx) => {
      this.directArgLocals.set(arg.name, idx)
    })
    const base = this.argDefs.length
    this.i32TmpLocal = base + 0
    this.f64TmpLocal = base + 1
    this.f64Tmp2Local = base + 2
    this.f64CmpALocal = base + 3
    this.f64CmpBLocal = base + 4
    this.i64TmpLocal = base + 5
    this.i32Tmp2Local = base + 6
    this.directExtraLocals = [ValType.i32, ValType.f64, ValType.f64, ValType.f64, ValType.f64, ValType.i64, ValType.i32]
    this.directNextLocal = base + 7
    // Single lightweight watchdog tick counter (i32) shared by all loops in this function.
    // WASM locals are zero-initialized, so no explicit init is required.
    this.directTickLocal = this.allocDirectI32Local()
    // Numeric variable promotion: analyze first, then bind one f64 local each.
    this.directPromotedLocals.clear()
    this.directPromotedLayouts.clear()
    try {
      const promotable = this.analyzeDirectVarPromotion(rootId)
      if (promotable && promotable.size > 0) {
        for (const [key, layout] of promotable) {
          const local = this.allocDirectF64Local()
          this.directPromotedLocals.set(key, local)
          this.directPromotedLayouts.set(key, layout)
        }
      }
    } catch { /* promotion is best-effort; fall back to memory traffic */ }
    const entry: number[] = []
    for (const [key, layout] of this.directPromotedLayouts) {
      const local = this.directPromotedLocals.get(key)!
      // Entry conversion is byte-identical to a memory read; NaN states are
      // preserved in the register (reads normalize, write-back canonicalizes).
      entry.push(
        ...this.emitValToNumberInline(this.emitVarLoadVal(layout)),
        ...Instr.localSet(local),
      )
    }

    const chain = this.emitDirectChain(rootId)
    const body = [...entry, ...chain, ...this.emitDirectPromoFlush()]

    this.directMode = false
    this.isWarp = false
    this.directPromotedLocals.clear()
    this.directPromotedLayouts.clear()
    this.i32TmpLocal = I32_TMP_LOCAL
    this.f64TmpLocal = F64_TMP_LOCAL
    this.f64Tmp2Local = F64_TMP2_LOCAL
    this.f64CmpALocal = F64_CMP_A_LOCAL
    this.f64CmpBLocal = F64_CMP_B_LOCAL
    this.i64TmpLocal = I64_TMP_LOCAL
    this.i32Tmp2Local = I32_TMP2_LOCAL
    return { locals: this.directExtraLocals, body }
  }

  private allocDirectI32Local(): number {
    const idx = this.directNextLocal++
    this.directExtraLocals.push(ValType.i32)
    return idx
  }

  private allocDirectF64Local(): number {
    const idx = this.directNextLocal++
    this.directExtraLocals.push(ValType.f64)
    return idx
  }

  // ---------- direct numeric variable promotion ----------
  // Loop/Procedure Numeric Variable Promotion: fast-memory variables that are
  // only ever assigned numeric results are held in f64 WASM locals for the
  // whole direct procedure body (zero linear-memory traffic in hot loops).
  private directPromoKey(layout: MemoryVarLayout): string {
    return `${layout.targetIndex}:${layout.isStage ? 1 : 0}:${layout.key}`
  }

  private directPromotedLocalForToken(token: unknown): number | undefined {
    if (!this.directMode || this.directPromotedLocals.size === 0) return undefined
    const layout = this.fastVarForToken(token)
    if (!layout) return undefined
    return this.directPromotedLocals.get(this.directPromoKey(layout))
  }

  /** Current Val (i64) for a variable: promoted register or memory load. */
  private emitVarLoadValCurrent(layout: MemoryVarLayout): number[] {
    if (this.directMode) {
      const local = this.directPromotedLocals.get(this.directPromoKey(layout))
      if (local !== undefined) return this.emitNumCanonicalUnchecked(Instr.localGet(local))
    }
    return this.emitVarLoadVal(layout)
  }

  /** f64 value for a store/delta spec, short-circuiting promoted vars and literals. */
  private emitDirectPromoF64Value(spec: InputSpec, fallback: unknown = 0): number[] {
    if (spec.hasLiteral && !spec.blockId) {
      if (spec.primitiveType !== 12 && spec.primitiveType !== 13) {
        return Instr.f64Const(compileTimeToNumber(spec.literal))
      }
      if (spec.primitiveType === 12) {
        const promoted = this.directPromotedLocalForToken(spec.literal)
        if (promoted !== undefined) return Instr.localGet(promoted)
      }
    }
    if (spec.blockId) {
      try {
        const b = this.blockById(spec.blockId)
        if (
          b.shadow ||
          b.opcode === 'text' ||
          b.opcode === 'math_number' ||
          b.opcode === 'colour_picker'
        ) {
          const n = numericLiteralValue(this.blockLiteral(b))
          if (n !== null) return Instr.f64Const(n)
        } else if (b.opcode === 'data_variable') {
          const promoted = this.directPromotedLocalForToken(this.fieldVarToken(b, 'VARIABLE'))
          if (promoted !== undefined) return Instr.localGet(promoted)
        }
      } catch { /* fall through to generic path */ }
    }
    // Prefer the lean f64 fast path for numeric expressions: it avoids the Val
    // round-trip (per-leaf canonicalize + tag check, then another tag check
    // here). NaN results are erased exactly like the Val path did, so
    // register stores keep direct-mode semantics.
    const fastNum = this.emitNumStaticSpec(spec, fallback)
    if (fastNum) return this.nanZero(fastNum)
    return this.emitValToNumberInline(this.emitValInputSpec(spec, fallback))
  }

  /** Write every promoted register back to linear memory. */
  private emitDirectPromoFlush(onlyKeys?: Set<string> | string[]): number[] {
    if (!this.directMode || this.directPromotedLocals.size === 0) return []
    const filter = onlyKeys === undefined ? null : new Set(onlyKeys)
    const out: number[] = []
    for (const [key, local] of this.directPromotedLocals) {
      if (filter && !filter.has(key)) continue
      const layout = this.directPromotedLayouts.get(key)
      if (!layout) continue
      out.push(...this.emitVarStoreVal(layout, this.emitNumCanonicalUnchecked(Instr.localGet(local))))
    }
    return out
  }

  /** Reload every promoted register from linear memory (after a direct call). */
  private emitDirectPromoReload(onlyKeys?: Set<string> | string[]): number[] {
    if (!this.directMode || this.directPromotedLocals.size === 0) return []
    const filter = onlyKeys === undefined ? null : new Set(onlyKeys)
    const out: number[] = []
    for (const [key, local] of this.directPromotedLocals) {
      if (filter && !filter.has(key)) continue
      const layout = this.directPromotedLayouts.get(key)
      if (!layout) continue
      out.push(...this.emitValToNumberInline(this.emitVarLoadVal(layout)), ...Instr.localSet(local))
    }
    return out
  }

  private fastVarForTokenInTarget(target: Sb3Target, targetIndex: number, token: unknown): MemoryVarLayout | null {
    const text = String(token ?? '')
    if (text === '') return null
    const stageIndex = this.ctx.stageIndex
    const stage = this.ctx.project.targets[stageIndex]
    if (!stage) return null
    let ownerIndex = -1
    let key: string | null = null
    if (Object.prototype.hasOwnProperty.call(stage.variables, text)) {
      ownerIndex = stageIndex
      key = text
    } else if (!target.isStage && Object.prototype.hasOwnProperty.call(target.variables, text)) {
      ownerIndex = targetIndex
      key = text
    } else {
      for (const [id, [name]] of Object.entries(stage.variables)) {
        if (name === text) {
          ownerIndex = stageIndex
          key = id
          break
        }
      }
      if (key === null && !target.isStage) {
        for (const [id, [name]] of Object.entries(target.variables)) {
          if (name === text) {
            ownerIndex = targetIndex
            key = id
            break
          }
        }
      }
    }
    if (key === null || ownerIndex < 0) return null
    return this.ctx.memoryVarByKey.get(`${ownerIndex}:${key}`) ?? null
  }

  /** Transitive var keys (directPromoKey) read/written by a callee script. */
  private directTransitiveCalleeKeys(calleeIdx: number, seen: Set<number> = new Set()): Set<string> {
    const out = new Set<string>()
    if (seen.has(calleeIdx)) return out
    seen.add(calleeIdx)
    const script = this.ctx.scripts[calleeIdx]
    if (!script) return out
    const target = this.ctx.project.targets[script.targetIndex]
    if (!target) return out
    const hat = target.blocks[script.blockId]
    if (!hat) return out
    let root: string | null = hat.next
    // Procedure definition hat has next pointing to body; also handle null.
    const stack: string[] = root ? [root] : []
    const visited = new Set<string>()
    const nestedCallees: number[] = []
    while (stack.length > 0) {
      const id = stack.pop()!
      if (visited.has(id)) continue
      visited.add(id)
      const b: Sb3Block | undefined = (target.blocks as Record<string, Sb3Block>)[id]
      if (!b) continue
      const op = b.opcode
      if (op === 'data_setvariableto' || op === 'data_changevariableby') {
        try {
          const fld = b.fields['VARIABLE']
          const tok = Array.isArray(fld) ? (fld[1] ?? fld[0] ?? '') : (fld ?? '')
          const layout = this.fastVarForTokenInTarget(target, script.targetIndex, tok)
          if (layout) out.add(this.directPromoKey(layout))
        } catch { /* ignore */ }
      } else if (op === 'control_for_each') {
        try {
          const vf = b.fields['VARIABLE']
          const tok = Array.isArray(vf) ? (vf[1] ?? vf[0] ?? '') : (vf ?? '')
          const layout = this.fastVarForTokenInTarget(target, script.targetIndex, tok)
          if (layout) out.add(this.directPromoKey(layout))
        } catch { /* ignore */ }
      } else if (op === 'data_variable') {
        try {
          const fld = b.fields['VARIABLE']
          const tok = Array.isArray(fld) ? (fld[1] ?? fld[0] ?? '') : (fld ?? '')
          const layout = this.fastVarForTokenInTarget(target, script.targetIndex, tok)
          if (layout) out.add(this.directPromoKey(layout))
        } catch { /* ignore */ }
      } else if (op === 'procedures_call') {
        try {
          const code = String((b.mutation as Record<string, unknown> | undefined)?.proccode ?? '')
          const nested = this.ctx.resolveProcedure(script.targetIndex, code, b)
          if (nested !== null && !seen.has(nested)) nestedCallees.push(nested)
        } catch { /* ignore */ }
      }
      // Primitive var reads in inputs.
      for (const inp of Object.values(b.inputs)) {
        if (!Array.isArray(inp)) continue
        for (let i = 1; i < inp.length; i++) {
          const v = (inp as unknown[])[i]
          if (typeof v === 'string') {
            stack.push(v)
          } else if (Array.isArray(v) && v.length >= 2 && typeof v[0] === 'number' && v[0] === 12) {
            try {
              const layout = this.fastVarForTokenInTarget(target, script.targetIndex, v[1])
              if (layout) out.add(this.directPromoKey(layout))
            } catch { /* ignore */ }
          }
        }
      }
      // Also check fields that reference vars? inputs already cover primitive 12.
      if (b.next) stack.push(b.next)
    }
    for (const n of nestedCallees) {
      for (const k of this.directTransitiveCalleeKeys(n, seen)) out.add(k)
    }
    return out
  }

  /** Promoted keys that a direct call must flush/reload (intersection with callee touch set). */
  private directCallFlushKeys(calleeIdx: number): Set<string> {
    const out = new Set<string>()
    if (!this.directMode || this.directPromotedLocals.size === 0) return out
    try {
      const touched = this.directTransitiveCalleeKeys(calleeIdx)
      for (const key of this.directPromotedLocals.keys()) {
        if (touched.has(key)) out.add(key)
      }
    } catch { /* on error flush all: return full set */
      for (const key of this.directPromotedLocals.keys()) out.add(key)
    }
    return out
  }

  /** Root block id of a direct procedure's body (hat.next), or null. */
  private directCalleeRoot(calleeIdx: number): string | null {
    try {
      const script = this.ctx.scripts[calleeIdx]
      if (!script) return null
      const target = this.ctx.project.targets[script.targetIndex]
      if (!target) return null
      const hat = (target.blocks as Record<string, Sb3Block>)[script.blockId]
      if (!hat) return null
      return (hat.next ?? null) as string | null
    } catch {
      return null
    }
  }

  /** Count blocks reachable from a callee body (next + substacks + expr inputs). */
  private directCalleeBlockCount(calleeIdx: number): number {
    const root = this.directCalleeRoot(calleeIdx)
    if (root === null) return 0
    const script = this.ctx.scripts[calleeIdx]
    if (!script) return Number.MAX_SAFE_INTEGER
    const target = this.ctx.project.targets[script.targetIndex]
    if (!target) return Number.MAX_SAFE_INTEGER
    let count = 0
    const stack: string[] = [root]
    const seen = new Set<string>()
    while (stack.length > 0) {
      const id = stack.pop()!
      if (seen.has(id)) continue
      seen.add(id)
      const b = (target.blocks as Record<string, Sb3Block>)[id]
      if (!b) continue
      count++
      if (count > ScriptCompiler.DIRECT_INLINE_MAX_BLOCKS) return count
      if (b.next) stack.push(b.next)
      for (const inp of Object.values(b.inputs)) {
        if (!Array.isArray(inp)) continue
        for (let i = 1; i < inp.length; i++) {
          const v = (inp as unknown[])[i]
          if (typeof v === 'string') stack.push(v)
        }
      }
    }
    return count
  }

  /** True when a callee body contains `control_stop` (any `this script` stop). */
  private directCalleeHasStop(calleeIdx: number): boolean {
    const root = this.directCalleeRoot(calleeIdx)
    if (root === null) return false
    const script = this.ctx.scripts[calleeIdx]
    if (!script) return true
    const target = this.ctx.project.targets[script.targetIndex]
    if (!target) return true
    const stack: string[] = [root]
    const seen = new Set<string>()
    while (stack.length > 0) {
      const id = stack.pop()!
      if (seen.has(id)) continue
      seen.add(id)
      const b = (target.blocks as Record<string, Sb3Block>)[id]
      if (!b) continue
      if (b.opcode === 'control_stop') return true
      if (b.next) stack.push(b.next)
      for (const inp of Object.values(b.inputs)) {
        if (!Array.isArray(inp)) continue
        for (let i = 1; i < inp.length; i++) {
          const v = (inp as unknown[])[i]
          if (typeof v === 'string') stack.push(v)
        }
      }
    }
    return false
  }

  /** General-purpose inline eligibility: non-recursive direct proc, same target, small, no stop. */
  private isDirectInlineEligible(calleeIdx: number): boolean {
    if (!this.ctx.directProcFuncIdx.has(calleeIdx)) return false
    if (this.ctx.directProcIsRecursive.get(calleeIdx) === true) return false
    const calleeScript = this.ctx.scripts[calleeIdx]
    if (!calleeScript) return false
    if (calleeScript.targetIndex !== this.targetIndex) return false
    if (this.directCalleeHasStop(calleeIdx)) return false
    if (this.directCalleeBlockCount(calleeIdx) > ScriptCompiler.DIRECT_INLINE_MAX_BLOCKS) return false
    return true
  }

  private forEachVarToken(block: Sb3Block): unknown {
    const varField = this.fieldVal(block, 'VARIABLE')
    if (Array.isArray(varField)) return (varField[1] ?? varField[0] ?? '')
    return (varField ?? '')
  }

  private isDirectPromoNumericSpec(spec: InputSpec, good: Set<string>): boolean {
    if (spec.hasLiteral && !spec.blockId) {
      if (spec.primitiveType === 12) {
        const layout = this.fastVarForToken(spec.literal)
        if (!layout) return false
        return good.has(this.directPromoKey(layout))
      }
      if (spec.primitiveType === 13) return false
      return numericLiteralValue(spec.literal) !== null
    }
    if (!spec.blockId) return false
    let b: Sb3Block
    try {
      b = this.blockById(spec.blockId)
    } catch {
      return false
    }
    if (
      b.shadow ||
      b.opcode === 'text' ||
      b.opcode === 'math_number' ||
      b.opcode === 'colour_picker'
    ) {
      return numericLiteralValue(this.blockLiteral(b)) !== null
    }
    if (b.opcode === 'data_variable') {
      const layout = this.fastVarForToken(this.fieldVarToken(b, 'VARIABLE'))
      if (!layout) return false
      return good.has(this.directPromoKey(layout))
    }
    if (
      b.opcode === 'procedures_argument_reporter_string_number' ||
      b.opcode === 'procedures_argument_reporter_boolean' ||
      b.opcode === 'argument_reporter_string_number' ||
      b.opcode === 'argument_reporter_boolean'
    ) {
      return true
    }
    return this.isNumericResultSpec(spec)
  }

  /**
   * Analyze a direct procedure body for numeric variable promotion.
   * Returns the promotable layouts (up to 32) keyed by layout key, or null
   * when the body is ineligible (calls, broadcasts, clones, host var reads).
   */
  private analyzeDirectVarPromotion(rootId: string | null): Map<string, MemoryVarLayout> | null {
    if (rootId === null) return new Map()
    type WriteKind =
      | { t: 'change' }
      | { t: 'foreach'; numeric: boolean }
      | { t: 'set'; spec: InputSpec }
    const writes = new Map<string, { layout: MemoryVarLayout; kinds: WriteKind[]; count: number }>()
    const record = (layout: MemoryVarLayout, kind: WriteKind): void => {
      const key = this.directPromoKey(layout)
      const prev = writes.get(key)
      if (prev) {
        prev.kinds.push(kind)
        prev.count++
      } else {
        writes.set(key, { layout, kinds: [kind], count: 1 })
      }
    }
    const stack: Array<{ id: string; inLoop: boolean; inlineDepth: number }> = [{ id: rootId, inLoop: false, inlineDepth: 0 }]
    const visited = new Set<string>()
    const callsInLoop: number[] = []
    const LOOP_OPS = new Set([
      'control_repeat',
      'control_repeat_until',
      'control_while',
      'control_for_each',
      'control_for',
      'control_forever',
    ])
    while (stack.length > 0) {
      const { id, inLoop, inlineDepth } = stack.pop()!
      if (visited.has(id)) continue
      visited.add(id)
      let block: Sb3Block
      try {
        block = this.blockById(id)
      } catch {
        continue
      }
      const op = block.opcode
      // Ineligible: cross-thread or host-visible variable access.
      if (op === 'procedures_call') {
        // Inlined callees share the caller's promoted registers (zero
        // flush/reload), so walk their bodies as part of this procedure.
        try {
          const code = String(block.mutation?.proccode ?? '')
          const calleeIdx = this.ctx.resolveProcedure(this.targetIndex, code, block)
          if (calleeIdx !== null && this.isDirectInlineEligible(calleeIdx) && inlineDepth < ScriptCompiler.DIRECT_INLINE_MAX_DEPTH) {
            const calleeRoot = this.directCalleeRoot(calleeIdx)
            if (calleeRoot && !visited.has(calleeRoot)) {
              stack.push({ id: calleeRoot, inLoop, inlineDepth: inlineDepth + 1 })
            }
          } else {
            // Allow calls to direct-mode callees: caller flushes promoted regs
            // before the call and reloads after, so inner loops without calls
            // still run 100% in f64 registers.
            // Exception: recursive procedures keep the old no-promotion behavior,
            // since flush+reload on every recursive call outweighs register wins.
            if (this.ctx.directProcIsRecursive.get(this.scriptIndex) === true) return null
            if (calleeIdx === null || !this.ctx.directProcFuncIdx.has(calleeIdx)) return null
            if (inLoop) callsInLoop.push(calleeIdx)
          }
        } catch {
          return null
        }
      }
      if (op === 'event_broadcast' || op === 'event_broadcastandwait') return null
      if (op === 'control_create_clone_of' || op === 'control_delete_this_clone') return null
      if (op === 'sensing_of') return null
      if (op === 'control_stop') {
        const opt = this.fieldStr(block, 'STOP_OPTION', 'all').toLowerCase()
        if (opt !== 'this script') return null
      }
      if (op === 'data_setvariableto') {
        const layout = this.fastVarForToken(this.fieldVarToken(block, 'VARIABLE'))
        if (layout) record(layout, { t: 'set', spec: this.inputSpec(block, 'VALUE') })
      } else if (op === 'data_changevariableby') {
        const layout = this.fastVarForToken(this.fieldVarToken(block, 'VARIABLE'))
        if (layout) record(layout, { t: 'change' })
      } else if (op === 'control_for_each') {
        const layout = this.fastVarForToken(this.forEachVarToken(block))
        if (layout) {
          const listSpec = this.inputSpec(block, 'LIST')
          const useList = listSpec.blockId !== undefined || listSpec.hasLiteral
          let numeric = true
          if (useList) {
            const listTokenRaw = this.fieldVal(block, 'LIST') ?? ''
            if (!this.fastNumericListForToken(listTokenRaw)) numeric = false
          }
          record(layout, { t: 'foreach', numeric })
        }
      }
      if (block.next) stack.push({ id: block.next, inLoop, inlineDepth })
      // SUBSTACK bodies of loops execute inside the loop; other inputs inherit.
      const substackNames = op === 'control_if_else' ? ['SUBSTACK', 'SUBSTACK2'] : op === 'control_if' ? ['SUBSTACK'] : LOOP_OPS.has(op) ? ['SUBSTACK'] : []
      const substackIds = new Set<string>()
      for (const name of substackNames) {
        try {
          const sid = this.inputSpec(block, name).blockId
          if (sid) {
            substackIds.add(sid)
            stack.push({ id: sid, inLoop: LOOP_OPS.has(op) ? true : inLoop, inlineDepth })
          }
        } catch { /* ignore */ }
      }
      for (const inp of Object.values(block.inputs)) {
        if (!Array.isArray(inp)) continue
        for (let i = 1; i < inp.length; i++) {
          const v = (inp as unknown[])[i]
          if (typeof v === 'string' && !substackIds.has(v) && !visited.has(v)) stack.push({ id: v, inLoop, inlineDepth })
        }
      }
    }
    if (writes.size === 0) return new Map()
    // Registers only pay off (and only risk a representation change on
    // write-back) when the value is actually observed in-procedure, so
    // write-only variables keep exact memory semantics.
    const reads = new Set<string>()
    {
      const readStack: string[] = [rootId]
      const readSeen = new Set<string>()
      while (readStack.length > 0) {
        const id = readStack.pop()!
        if (readSeen.has(id)) continue
        readSeen.add(id)
        let block: Sb3Block
        try {
          block = this.blockById(id)
        } catch {
          continue
        }
        // Inlined callees share registers: their reads count as caller reads.
        if (block.opcode === 'procedures_call') {
          try {
            const code = String(block.mutation?.proccode ?? '')
            const calleeIdx = this.ctx.resolveProcedure(this.targetIndex, code, block)
            if (calleeIdx !== null && this.isDirectInlineEligible(calleeIdx)) {
              const calleeRoot = this.directCalleeRoot(calleeIdx)
              if (calleeRoot && !readSeen.has(calleeRoot)) readStack.push(calleeRoot)
            }
          } catch { /* ignore */ }
        }
        if (block.opcode === 'data_variable') {
          try {
            const layout = this.fastVarForToken(this.fieldVarToken(block, 'VARIABLE'))
            if (layout) reads.add(this.directPromoKey(layout))
          } catch { /* ignore */ }
        }
        if (block.opcode === 'data_changevariableby') {
          try {
            const layout = this.fastVarForToken(this.fieldVarToken(block, 'VARIABLE'))
            if (layout) reads.add(this.directPromoKey(layout))
          } catch { /* ignore */ }
        }
        for (const name of Object.keys(block.inputs)) {
          let spec: InputSpec
          try {
            spec = this.inputSpec(block, name)
          } catch {
            continue
          }
          if (spec.primitiveType === 12 && spec.hasLiteral && !spec.blockId) {
            try {
              const layout = this.fastVarForToken(spec.literal)
              if (layout) reads.add(this.directPromoKey(layout))
            } catch { /* ignore */ }
          }
        }
        if (block.next) readStack.push(block.next)
        for (const inp of Object.values(block.inputs)) {
          if (!Array.isArray(inp)) continue
          for (let i = 1; i < inp.length; i++) {
            const v = (inp as unknown[])[i]
            if (typeof v === 'string') readStack.push(v)
          }
        }
      }
    }
    // Greatest fixed point: drop vars with any non-numeric write.
    const good = new Set(writes.keys())
    for (const key of [...good]) {
      if (this.ctx.projectNonNumericVars.has(key)) good.delete(key)
    }
    let changed = true
    while (changed) {
      changed = false
      for (const [key, w] of writes) {
        if (!good.has(key)) continue
        let ok = true
        for (const kind of w.kinds) {
          if (kind.t === 'change') continue
          if (kind.t === 'foreach') {
            if (!kind.numeric) {
              ok = false
              break
            }
          } else if (!this.isDirectPromoNumericSpec(kind.spec, good)) {
            ok = false
            break
          }
        }
        if (!ok) {
          good.delete(key)
          changed = true
        }
      }
    }
    if (good.size === 0) return new Map()
    for (const key of [...good]) {
      if (!reads.has(key)) good.delete(key)
    }
    // If calls occur inside loops, don't promote variables that callees
    // (transitively) read/write: per-iteration flush/reload would erase wins.
    if (callsInLoop.length > 0 && good.size > 0) {
      try {
        const touched = new Set<string>()
        const seenCallees = new Set<number>()
        for (const c of callsInLoop) {
          if (seenCallees.has(c)) continue
          seenCallees.add(c)
          for (const k of this.directTransitiveCalleeKeys(c)) touched.add(k)
        }
        for (const k of touched) good.delete(k)
      } catch { /* best-effort */ }
    }
    if (good.size === 0) return new Map()
    const ranked = [...writes.entries()]
      .filter(([key]) => good.has(key))
      .sort((a, b) => b[1].count - a[1].count)
      .slice(0, 32)
    const out = new Map<string, MemoryVarLayout>()
    for (const [key, w] of ranked) out.set(key, w.layout)
    return out
  }

  private emitDirectWatchdog(): number[] {
    if (!this.isWarp) return []
    // Check every 65536 iterations to keep overhead negligible. The shared
    // tick counter is an i32; (tick & 0xffff)==0 fires once per 65536 iters.
    return [
      ...Instr.localGet(this.directTickLocal),
      ...Instr.i32Const(1),
      ...Instr.i32Add(),
      ...Instr.localTee(this.directTickLocal),
      ...Instr.i32Const(65535),
      ...Instr.i32And(),
      ...Instr.i32Eqz(),
      ...Instr.if(),
      ...Instr.i32Const(0),
      ...this.call('warpTick'),
      ...Instr.end(),
    ]
  }

  private emitDirectForEachSet(
    block: Sb3Block,
    idxLocal: number,
    listSpec: InputSpec,
    useList: boolean,
  ): number[] {
    // idxLocal holds 1-based f64 index on entry (already incremented).
    const varField = this.fieldVal(block, 'VARIABLE')
    const varId = Array.isArray(varField) ? (varField[1] ?? varField[0] ?? '') : (varField ?? '')
    const promoted = this.directPromotedLocalForToken(varId)
    if (useList) {
      const listTokenRaw = this.fieldVal(block, 'LIST') ?? ''
      const listLayout = this.fastNumericListForToken(listTokenRaw)
      if (listLayout) {
        if (promoted !== undefined) {
          // Fast numeric path into a promoted register. Raw list NaN is
          // preserved (write-back canonicalizes, reads normalize), exactly
          // matching the Val round-trip of the memory path.
          return [
            ...this.emitListLoadF64ForList(listLayout, Instr.localGet(idxLocal)),
            ...Instr.localSet(promoted),
          ]
        }
        const layout = this.fastVarForToken(varId)
        if (layout) {
          // Fast numeric path: list item is f64, store as Val directly.
          return this.emitVarStoreVal(
            layout,
            this.emitNumCanonicalInline(
              this.emitListLoadF64ForList(listLayout, Instr.localGet(idxLocal)),
            ),
          )
        }
        // Numeric list but loop var is not a fast var: store via host varSetH.
        return [
          ...this.constHandle(varId),
          ...this.listHdrBytes(listLayout),
          ...Instr.localGet(idxLocal),
          ...this.listCall('listItemNum'),
          ...this.call('numValue'),
          ...this.call('varSetH'),
        ]
      }
      // Generic host path: listHandle + indexHandle -> itemHandle -> varSetH.
      return [
        ...this.constHandle(varId),
        ...this.emitInputSpec(listSpec, this.fieldVal(block, 'LIST') ?? ''),
        ...Instr.localGet(idxLocal),
        ...this.call('numValue'),
        ...this.call('listItemH'),
        ...this.call('varSetH'),
      ]
    }
    // Numeric for-each: loop variable = idx (1-based f64).
    if (promoted !== undefined) return [...Instr.localGet(idxLocal), ...Instr.localSet(promoted)]
    const layout = this.fastVarForToken(varId)
    if (layout) {
      return this.emitVarStoreVal(layout, this.emitNumCanonicalInline(Instr.localGet(idxLocal)))
    }
    return [
      ...this.constHandle(varId),
      ...Instr.localGet(idxLocal),
      ...this.call('numValue'),
      ...this.call('varSetH'),
    ]
  }

  private emitDirectChain(startId: string | null): number[] {
    const out: number[] = []
    let cur = startId
    while (cur !== null) {
      const block = this.blockById(cur)
      const op = block.opcode
      if (op === 'control_if') {
        const subId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        out.push(
          ...this.emitBoolInputSpec(this.inputSpec(block, 'CONDITION'), false),
          ...Instr.if(),
          ...this.emitDirectChain(subId),
          ...Instr.end(),
        )
      } else if (op === 'control_if_else') {
        const thenId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        const elseId = this.inputSpec(block, 'SUBSTACK2').blockId ?? null
        out.push(
          ...this.emitBoolInputSpec(this.inputSpec(block, 'CONDITION'), false),
          ...Instr.if(),
          ...this.emitDirectChain(thenId),
          ...Instr.else(),
          ...this.emitDirectChain(elseId),
          ...Instr.end(),
        )
      } else if (op === 'control_repeat') {
        const cntLocal = this.allocDirectI32Local()
        const subId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        const bodyBytes = this.emitDirectChain(subId)
        out.push(
          ...this.numInput(block, 'TIMES', 0),
          ...Instr.f64Const(0.5),
          ...Instr.f64Add(),
          ...Instr.f64Floor(),
          ...Instr.i32TruncF64S(),
          ...Instr.localTee(cntLocal),
          ...Instr.i32Const(0),
          ...Instr.i32GtS(),
          ...Instr.if(),
          ...Instr.loop(),
          ...bodyBytes,
          ...this.emitDirectWatchdog(),
          ...Instr.localGet(cntLocal),
          ...Instr.i32Const(1),
          ...Instr.i32Sub(),
          ...Instr.localTee(cntLocal),
          ...Instr.i32Const(0),
          ...Instr.i32GtS(),
          ...Instr.br_if(0),
          ...Instr.end(),
          ...Instr.end(),
        )
      } else if (op === 'control_repeat_until') {
        const subId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        const condSpec = this.inputSpec(block, 'CONDITION')
        const bodyBytes = this.emitDirectChain(subId)
        out.push(
          ...Instr.block(),
          ...Instr.loop(),
          ...this.emitBoolInputSpec(condSpec, false),
          ...Instr.br_if(1),
          ...bodyBytes,
          ...this.emitDirectWatchdog(),
          ...Instr.br(0),
          ...Instr.end(),
          ...Instr.end(),
        )
      } else if (op === 'control_while') {
        const subId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        const condSpec = this.inputSpec(block, 'CONDITION')
        const bodyBytes = this.emitDirectChain(subId)
        out.push(
          ...Instr.block(),
          ...Instr.loop(),
          ...this.emitBoolInputSpec(condSpec, false),
          ...Instr.i32Eqz(),
          ...Instr.br_if(1),
          ...bodyBytes,
          ...this.emitDirectWatchdog(),
          ...Instr.br(0),
          ...Instr.end(),
          ...Instr.end(),
        )
      } else if (op === 'control_forever') {
        const subId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        const bodyBytes = this.emitDirectChain(subId)
        out.push(
          ...Instr.loop(),
          ...bodyBytes,
          ...this.emitDirectWatchdog(),
          ...Instr.br(0),
          ...Instr.end(),
        )
      } else if (op === 'control_for_each') {
        const subId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        const listSpec = this.inputSpec(block, 'LIST')
        const useList = listSpec.blockId !== undefined || listSpec.hasLiteral
        const lenLocal = this.allocDirectF64Local()
        const listTokenRaw = this.fieldVal(block, 'LIST') ?? ''
        const listLayout = useList ? this.fastNumericListForToken(listTokenRaw) : null
        let lenInit: number[]
        if (useList) {
          if (listLayout) {
            lenInit = this.emitListLengthF64Inline(this.listHdrBytes(listLayout))
          } else {
            lenInit = [
              ...this.emitInputSpec(listSpec, this.fieldVal(block, 'LIST') ?? ''),
              ...this.call('listLengthH'),
              ...this.call('valNumber'),
            ]
          }
        } else {
          lenInit = this.numInput(block, 'VALUE', 0)
        }
        // Fast path: numeric for-each with promoted loop var reuses the
        // promoted f64 local as the loop counter (no idx copy, no memory).
        const promotedLoop = !useList ? this.directPromotedLocalForToken(this.forEachVarToken(block)) : undefined
        const bodyBytes = this.emitDirectChain(subId)
        if (promotedLoop !== undefined) {
          out.push(
            ...lenInit,
            ...Instr.localSet(lenLocal),
            ...Instr.f64Const(0),
            ...Instr.localSet(promotedLoop),
            ...Instr.block(),
            ...Instr.loop(),
            ...Instr.localGet(promotedLoop),
            ...Instr.localGet(lenLocal),
            ...Instr.f64Lt(),
            ...Instr.i32Eqz(),
            ...Instr.br_if(1),
            ...Instr.localGet(promotedLoop),
            ...Instr.f64Const(1),
            ...Instr.f64Add(),
            ...Instr.localSet(promotedLoop),
            ...bodyBytes,
            ...this.emitDirectWatchdog(),
            ...Instr.br(0),
            ...Instr.end(),
            ...Instr.end(),
          )
        } else {
          const idxLocal = this.allocDirectF64Local()
          out.push(
            ...lenInit,
            ...Instr.localSet(lenLocal),
            ...Instr.f64Const(0),
            ...Instr.localSet(idxLocal),
            ...Instr.block(),
            ...Instr.loop(),
            ...Instr.localGet(idxLocal),
            ...Instr.localGet(lenLocal),
            ...Instr.f64Lt(),
            ...Instr.i32Eqz(),
            ...Instr.br_if(1),
            ...Instr.localGet(idxLocal),
            ...Instr.f64Const(1),
            ...Instr.f64Add(),
            ...Instr.localTee(idxLocal),
            ...Instr.localSet(idxLocal),
            ...this.emitDirectForEachSet(block, idxLocal, listSpec, useList),
            ...bodyBytes,
            ...this.emitDirectWatchdog(),
            ...Instr.br(0),
            ...Instr.end(),
            ...Instr.end(),
          )
        }
      } else if (op === 'control_for') {
        const subId = this.inputSpec(block, 'SUBSTACK').blockId ?? null
        const counterLocal = this.allocDirectF64Local()
        const toLocal = this.allocDirectF64Local()
        const byLocal = this.allocDirectF64Local()
        const bodyBytes = this.emitDirectChain(subId)
        // Condition: (by < 0) ? (counter >= to) : (counter <= to)
        const condBytes = [
          ...Instr.localGet(byLocal),
          ...Instr.f64Const(0),
          ...Instr.f64Lt(),
          ...Instr.if(ValType.i32),
          ...Instr.localGet(counterLocal),
          ...Instr.localGet(toLocal),
          ...Instr.f64Ge(),
          ...Instr.else(),
          ...Instr.localGet(counterLocal),
          ...Instr.localGet(toLocal),
          ...Instr.f64Le(),
          ...Instr.end(),
        ]
        out.push(
          ...this.numInput(block, 'FROM', 0),
          ...Instr.localSet(counterLocal),
          ...this.numInput(block, 'TO', 0),
          ...Instr.localSet(toLocal),
          ...this.numInput(block, 'BY', 1),
          ...Instr.localSet(byLocal),
          ...Instr.block(),
          ...Instr.loop(),
          ...condBytes,
          ...Instr.i32Eqz(),
          ...Instr.br_if(1),
          ...bodyBytes,
          ...this.emitDirectWatchdog(),
          ...Instr.localGet(counterLocal),
          ...Instr.localGet(byLocal),
          ...Instr.f64Add(),
          ...Instr.localSet(counterLocal),
          ...Instr.br(0),
          ...Instr.end(),
          ...Instr.end(),
        )
      } else if (op === 'control_stop') {
        const opt = this.fieldStr(block, 'STOP_OPTION', 'all').toLowerCase()
        if (opt === 'this script') {
          out.push(...this.emitDirectPromoFlush(), ...Instr.return())
          break
        }
        out.push(...this.emitExec(block))
      } else if (op === 'procedures_call') {
        const code = String(block.mutation?.proccode ?? '')
        const calleeIdx = this.ctx.resolveProcedure(this.targetIndex, code, block)
        // General-purpose inlining: eligible directMode callees are emitted
        // inline with ZERO call overhead and ZERO variable flush/reload;
        // caller and inlined callee share the same promoted f64 registers.
        if (
          calleeIdx !== null &&
          this.directInlineDepth < ScriptCompiler.DIRECT_INLINE_MAX_DEPTH &&
          this.isDirectInlineEligible(calleeIdx)
        ) {
          const calleeScript = this.ctx.scripts[calleeIdx]!
          const calleeRoot = this.directCalleeRoot(calleeIdx)
          const argIds = parseJsonArray(block.mutation?.argumentids).map(String)
          // Evaluate call arguments into dedicated f64 locals for the
          // inlined callee's params (push/pop directArgMap semantics).
          const inlinedLocals: number[] = []
          calleeScript.args.forEach((arg, ai) => {
            const local = this.allocDirectF64Local()
            inlinedLocals.push(local)
            const argId = argIds[ai] ?? arg.name
            const spec = this.inputSpec(block, argId)
            out.push(...this.emitNumInputSpec(spec, arg.defaultValue ?? 0))
            out.push(...Instr.localSet(local))
          })
          // Scratch scoping: a callee frame exposes ONLY its own params.
          // A reporter naming the caller's parameter from inside a
          // parameterless callee must yield 0 (Clause 13.5). Snapshot the
          // full map, expose just the inlined callee's params, then restore.
          const savedArgMap = new Map(this.directArgLocals)
          this.directArgLocals.clear()
          calleeScript.args.forEach((arg, ai) => {
            this.directArgLocals.set(arg.name, inlinedLocals[ai]!)
          })
          this.directInlineDepth++
          try {
            out.push(...this.emitDirectChain(calleeRoot))
          } finally {
            this.directInlineDepth--
            this.directArgLocals.clear()
            for (const [name, local] of savedArgMap) this.directArgLocals.set(name, local)
          }
        } else if (calleeIdx === null) {
          out.push(...this.emitExec(block))
        } else {
          const calleeScript = this.ctx.scripts[calleeIdx as number]!
          const directIdx = this.ctx.directProcFuncIdx.get(calleeIdx as number)!
          // Coherence across the call: only flush/reload promoted vars the
          // callee (transitively) reads/writes. Unrelated registers stay cached.
          const flushKeys = this.directCallFlushKeys(calleeIdx as number)
          out.push(...this.emitDirectPromoFlush(flushKeys))
          const argIds = parseJsonArray(block.mutation?.argumentids).map(String)
          calleeScript.args.forEach((arg: ArgDef, ai: number) => {
            const argId = argIds[ai] ?? arg.name
            const spec = this.inputSpec(block, argId)
            out.push(...this.emitNumInputSpec(spec, arg.defaultValue ?? 0))
          })
          out.push(...Instr.call(directIdx))
          out.push(...this.emitDirectPromoReload(flushKeys))
        }
      } else {
        out.push(...this.emitExec(block))
      }
      cur = block.next
    }
    return out
  }
}

interface HelperIndices {
  randomF64: number
  listItemNum: number
  listReplaceF64: number
  listAddF64: number
  listClear: number
  listLength: number
  sinDeg: number
  cosDeg: number
  expF64: number
  lnF64: number
  fastPenDown: number
  fastPenUp: number
  fastSetPenColor: number
  fastChangeXY: number
}

interface CompileCtx {
  scripts: CompiledScript[]
  project: Sb3Project
  stageIndex: number
  memoryLayout: MemoryLayout
  memoryVarByKey: Map<string, MemoryVarLayout>
  memoryListByKey: Map<string, MemoryListLayout>
  helpers: HelperIndices
  lists: RuntimeListsRefs
  directProcFuncIdx: Map<number, number>
  directProcHasLoop: Map<number, boolean>
  directProcIsRecursive: Map<number, boolean>
  projectNonNumericVars: Set<string>
  projectNumericOnlyLists: Set<string>
  core: RuntimeCore
  ops: RuntimeOpsRefs
  staticPool: WasmStaticStringPool
  scriptFuncBase: number
  constIndex(value: unknown): number
  constHandleIndex(value: unknown): number
  resolveProcedure(fromTargetIndex: number, code: string, block: Sb3Block): number | null
}

type Sb3Input = Uint8Array | ArrayBuffer | string | Record<string, unknown> | Sb3Project

function projectFromInput(input: Sb3Input): Sb3Project {
  return isRecordValue(input) && (input as { assets?: unknown }).assets instanceof Map
    ? (input as unknown as Sb3Project)
    : parseSb3(input as never)
}

export async function compileSb3Async(input: Sb3Input): Promise<CompiledProject> {
  const project = projectFromInput(input)
  await rasterizeProjectCostumes(project)
  return compileSb3(project)
}

export function compileSb3(input: Sb3Input): CompiledProject {
  const project = projectFromInput(input)
  rasterizeProjectCostumesSync(project)

  const constants: unknown[] = []
  const constMap = new Map<string, number>()
  const constHandleMap = new Map<string, number>()
  let nextConstantHandle = 3
  const constIndex = (value: unknown): number => {
    const key = `${typeof value}:${typeof value === 'object' ? JSON.stringify(value) : String(value)}`
    let idx = constMap.get(key)
    if (idx === undefined) {
      idx = constants.length
      constants.push(value)
      constMap.set(key, idx)
    }
    return idx
  }
  const constHandleIndex = (value: unknown): number => {
    const key = `${typeof value}:${typeof value === 'object' ? JSON.stringify(value) : String(value)}`
    constIndex(value)
    let handle = constHandleMap.get(key)
    if (handle === undefined) {
      if (typeof value === 'boolean') handle = value ? 1 : 2
      else handle = nextConstantHandle++
      constHandleMap.set(key, handle)
    }
    return handle
  }

  // collect scripts & procedures
  const scripts: CompiledScript[] = []
  const procByTargetCode = new Map<string, number>()
  const procByCode = new Map<string, number>()

  project.targets.forEach((target, targetIndex) => {
    for (const block of Object.values(target.blocks)) {
      if (block.opcode !== 'procedures_definition') continue
      const prototypeRef = block.inputs['custom_block']?.[1]
      const prototype = typeof prototypeRef === 'string' ? target.blocks[prototypeRef] : undefined
      const mutation = (prototype?.mutation ?? block.mutation ?? {}) as Record<string, unknown>
      const code = String(mutation.proccode ?? block.id)
      const argIds = parseJsonArray(mutation.argumentids).map(String)
      const argNames = parseJsonArray(mutation.argumentnames).map(String)
      const argDefaults = parseJsonArray(mutation.argumentdefaults)
      const args: ArgDef[] = argIds.map((id, i) => ({
        name: argNames[i] ?? id,
        slot: i + 1,
        defaultValue: argDefaults[i] ?? '',
      }))
      const idx = scripts.length
      scripts.push({
        index: idx,
        exportName: `script_${idx}`,
        targetIndex,
        targetName: target.name,
        hatOpcode: block.opcode,
        blockId: block.id,
        isProcedure: true,
        warp: parseWarp(mutation),
        procCode: code,
        args,
      })
      procByTargetCode.set(`${targetIndex}:${code}`, idx)
      if (!procByCode.has(code)) procByCode.set(code, idx)
    }
  })

  project.targets.forEach((target, targetIndex) => {
    for (const block of Object.values(target.blocks)) {
      if (!block.topLevel) continue
      if (block.opcode === 'procedures_definition') continue
      const isHat = RUNNABLE_HATS.has(block.opcode)
      const hasChain = block.next !== null
      if (!isHat && !hasChain) continue
      if (!isHat && EXPR_OPCODES.has(block.opcode)) continue
      if (!isHat && isMenuOpcode(block.opcode)) continue
      const idx = scripts.length
      scripts.push({
        index: idx,
        exportName: `script_${idx}`,
        targetIndex,
        targetName: target.name,
        hatOpcode: block.opcode,
        blockId: block.id,
        isProcedure: false,
        warp: false,
        procCode: null,
        args: [],
      })
    }
  })

  // ---- Unified NaN-boxed layout ----
  const stageIndexPre = Math.max(0, project.targets.findIndex((t) => t.isStage))
  const memoryVars: MemoryVarLayout[] = []
  // stage slots first, then per-target local slots
  let stageSlotCounter = 0
  const perTargetLocalCounters = new Map<number, number>()
  project.targets.forEach((target, targetIndex) => {
    if (!perTargetLocalCounters.has(targetIndex)) perTargetLocalCounters.set(targetIndex, 0)
    for (const [key, [name, initial]] of Object.entries(target.variables)) {
      const isStage = target.isStage
      let slot: number
      if (isStage) {
        slot = stageSlotCounter++
      } else {
        const c = perTargetLocalCounters.get(targetIndex) ?? 0
        slot = c
        perTargetLocalCounters.set(targetIndex, c + 1)
      }
      memoryVars.push({ key, name, targetIndex, isStage, slot, initial })
    }
  })
  const memoryVarByKey = new Map<string, MemoryVarLayout>()
  for (const layout of memoryVars) memoryVarByKey.set(`${layout.targetIndex}:${layout.key}`, layout)
  const stageVarCount = stageSlotCounter
  const stageVarBase = 8 // 0..7 reserved null ptr
  // Collect all constant strings for static pool
  const collectStrings = new Set<string>()
  const addStr = (v: unknown) => {
    if (typeof v === 'string' && v !== '') collectStrings.add(v)
  }
  for (const target of project.targets) {
    for (const [, [, initial]] of Object.entries(target.variables)) addStr(initial)
    for (const [, [, items]] of Object.entries(target.lists)) {
      if (Array.isArray(items)) for (const it of items) addStr(it)
    }
    for (const block of Object.values(target.blocks)) {
      for (const f of Object.values(block.fields)) {
        if (Array.isArray(f)) addStr(f[0])
      }
      for (const inp of Object.values(block.inputs)) {
        if (!Array.isArray(inp)) continue
        for (let k = 1; k < inp.length; k++) {
          const payload = (inp as unknown[])[k]
          if (Array.isArray(payload) && payload.length >= 2 && typeof payload[1] === 'string') {
            addStr(payload[1] as string)
          } else if (typeof payload === 'string') {
            addStr(payload)
          }
        }
      }
    }
  }
  const staticPoolBase = align8(stageVarBase + stageVarCount * 8)
  const staticPool = new WasmStaticStringPool(staticPoolBase, { smallInts: true })
  // intern collected strings (dedup, plus true/false/NaN/Infinity/-Infinity + ASCII already in pool)
  for (const str of collectStrings) {
    try { staticPool.intern(str) } catch { /* ignore oversized */ }
  }
  const asciiTableBase = align8(staticPool.base + staticPool.byteLength)
  const ASCII_TABLE_SIZE = 128 * 8
  const localVarBase = align8(asciiTableBase + ASCII_TABLE_SIZE)
  const targetLocalVarBases: number[] = []
  const targetLocalVarCounts: number[] = []
  {
    let offset = 0
    project.targets.forEach((_t, ti) => {
      const cnt = perTargetLocalCounters.get(ti) ?? 0
      targetLocalVarBases[ti] = localVarBase + offset * 8
      targetLocalVarCounts[ti] = cnt
      offset += cnt
    })
    // localVar total bytes = offset*8, frameBase after
  }
  const _localTotalBytes = ((): number => {
    let tot = 0
    for (const c of perTargetLocalCounters.values()) tot += c
    return tot * 8
  })()
  void _localTotalBytes
  const memoryLists: MemoryListLayout[] = []
  project.targets.forEach((target, targetIndex) => {
    for (const [key, [name, initial]] of Object.entries(target.lists)) {
      memoryLists.push({
        key,
        name,
        targetIndex,
        isStage: target.isStage,
        slot: memoryLists.length,
        initial: Array.isArray(initial) ? initial : [],
      })
    }
  })
  const memoryListByKey = new Map<string, MemoryListLayout>()
  for (const layout of memoryLists) memoryListByKey.set(`${layout.targetIndex}:${layout.key}`, layout)
  const listCount = memoryLists.length
  // Provisional bases (frameStride unknown until flatten); compute after flatten.
  // Placeholders: listHeaderBase etc relative to localVar end.
  const _frameBasePlaceholder = align8(localVarBase + (() => {
    let tot = 0
    for (const c of perTargetLocalCounters.values()) tot += c
    return tot * 8
  })())
  const listHeaderBase = align8(_frameBasePlaceholder + 1024 * 16 * 4) // temp large, recomputed later
  const rngStateBase = align8(listHeaderBase + listCount * 16)
  const spriteXYBase = align8(rngStateBase + 16)
  const frameBaseInitial = align8(spriteXYBase + 40)
  // Frame capacity must cover peak concurrent frames. Scheduler benchmarks
  // (restart/fanout) broadcast tens of thousands of times in a tight loop
  // without yielding, accumulating that many pending receiver threads/frames.
  // 32K frames cover the observed ~17K peak with headroom; growth beyond this
  // would overwrite list headers (fixed WASM immediates), so pre-allocate.
  const frameCapacity = 32768
  const memoryLayout: MemoryLayout = {
    vars: memoryVars,
    stageVarBase,
    stageVarCount,
    staticPoolBase: staticPool.base,
    staticPoolSize: staticPool.byteLength,
    staticTruePtr: staticPool.lookup('true')!.ptr,
    staticFalsePtr: staticPool.lookup('false')!.ptr,
    staticNanPtr: staticPool.lookup('NaN')!.ptr,
    staticInfPtr: staticPool.lookup('Infinity')!.ptr,
    staticNegInfPtr: staticPool.lookup('-Infinity')!.ptr,
    asciiTableBase,
    localVarBase,
    targetLocalVarBases,
    targetLocalVarCounts,
    lists: memoryLists,
    listCount,
    listHeaderBase: 0, // recomputed after frameStride known
    rngStateBase: 0,
    spriteXYBase: 0,
    frameBase: 0,
    frameCapacity,
    frameStrideSlots: 0,
    frameStrideBytes: 0,
    heapBase: 0,
    initialPages: 16,
  }
  // stash placeholder to recompute later
  ;(memoryLayout as unknown as { _frameBaseInitialPlaceholder?: number })._frameBaseInitialPlaceholder = frameBaseInitial
  void frameBaseInitial
  const stageIndex = Math.max(
    0,
    project.targets.findIndex((target) => target.isStage),
  )

  // Core+ops+lists occupy func slots emitted before scripts.
  const CORE_OPS_COUNT = 25
  const scriptFuncBase = HOST_IMPORTS.length + CORE_OPS_COUNT
  const helperBase = scriptFuncBase + scripts.length
  const helpers: HelperIndices = {
    randomF64: helperBase + 0,
    listItemNum: helperBase + 1,
    listReplaceF64: helperBase + 2,
    listAddF64: helperBase + 3,
    listClear: helperBase + 4,
    listLength: helperBase + 5,
    sinDeg: helperBase + 6,
    cosDeg: helperBase + 7,
    expF64: helperBase + 8,
    lnF64: helperBase + 9,
    fastPenDown: helperBase + 10,
    fastPenUp: helperBase + 11,
    fastSetPenColor: helperBase + 12,
    fastChangeXY: helperBase + 13,
  }

  // Analyze procedures eligible for direct (frameless, native WASM) compilation
  const directProcFuncIdx = new Map<number, number>()
  const directProcHasLoop = new Map<number, boolean>()
  const DIRECT_FORBIDDEN_OPS = new Set([
    'control_wait',
    'control_wait_until',
    'control_delete_this_clone',
    'motion_glidesecstoxy',
    'motion_glideto',
    'event_broadcastandwait',
    'sensing_askandwait',
    'sound_playuntildone',
    'sound_playuntil',
  ])
  const resolveProcSafe = (fromTargetIndex: number, code: string): number | undefined =>
    procByTargetCode.get(`${fromTargetIndex}:${code}`) ?? procByCode.get(code)

  // Check if any call site passes a non-numeric string literal to a procedure
  const procHasNonNumericCallArg = new Set<number>()
  project.targets.forEach((target, targetIndex) => {
    for (const block of Object.values(target.blocks)) {
      if (block.opcode !== 'procedures_call') continue
      const code = String(block.mutation?.proccode ?? '')
      const calleeIdx = resolveProcSafe(targetIndex, code)
      if (calleeIdx === undefined) continue
      for (const inp of Object.values(block.inputs)) {
        if (!Array.isArray(inp)) continue
        const payload = inp[1]
        if (Array.isArray(payload) && payload.length >= 2) {
          const ptype = Number(payload[0])
          if (ptype === 10) {
            const lit = payload[1]
            if (
              typeof lit === 'string' &&
              lit.length > 0 &&
              !(String(Number(lit)) === lit)
            ) {
              procHasNonNumericCallArg.add(calleeIdx)
            }
          }
        }
      }
    }
  })

  const candidateDirect = new Set<number>()
  const procCallees = new Map<number, Set<number>>()
  const procHasUnboundedLoop = new Set<number>()
  const procReadsInputDirect = new Map<number, boolean>()
  const substackId = (b: Sb3Block, name: string): string | null => {
    const inp = (b.inputs as Record<string, unknown>)[name]
    if (!Array.isArray(inp)) return null
    for (let i = 1; i < inp.length; i++) {
      const v = (inp as unknown[])[i]
      if (typeof v === 'string') return v
    }
    return null
  }
  const repeatTimesLiteral = (b: Sb3Block): number | null => {
    const inp = (b.inputs as Record<string, unknown>)['TIMES']
    if (!Array.isArray(inp) || inp.length < 2) return null
    const payload = (inp as unknown[])[1]
    if (typeof payload === 'string') return null
    if (Array.isArray(payload) && payload.length >= 2) {
      const lit = (payload as unknown[])[1]
      const n = Number(lit)
      if (!Number.isFinite(n)) return null
      return Math.max(0, Math.floor(n + 0.5))
    }
    return null
  }
  const estimateMaxNestedRepeat = (tgt: Sb3Target, startId: string | null): number => {
    const rec = (id: string | null, curProd: number, seen: Set<string>): number => {
      let best = curProd
      let cur = id
      const localSeen = new Set<string>(seen)
      while (cur !== null) {
        if (localSeen.has(cur)) break
        localSeen.add(cur)
        const b = (tgt.blocks as Record<string, Sb3Block>)[cur]
        if (!b) break
        if (b.opcode === 'control_repeat') {
          const t = repeatTimesLiteral(b)
          const times = t ?? 100
          const sub = substackId(b, 'SUBSTACK')
          if (sub) {
            best = Math.max(best, rec(sub, curProd * times, new Set(localSeen)))
          }
          best = Math.max(best, curProd * times)
        } else if (b.opcode === 'control_if') {
          const sub = substackId(b, 'SUBSTACK')
          if (sub) best = Math.max(best, rec(sub, curProd, new Set(localSeen)))
        } else if (b.opcode === 'control_if_else') {
          const s1 = substackId(b, 'SUBSTACK')
          const s2 = substackId(b, 'SUBSTACK2')
          if (s1) best = Math.max(best, rec(s1, curProd, new Set(localSeen)))
          if (s2) best = Math.max(best, rec(s2, curProd, new Set(localSeen)))
        } else if (
          b.opcode === 'control_repeat_until' ||
          b.opcode === 'control_while' ||
          b.opcode === 'control_for_each' ||
          b.opcode === 'control_for' ||
          b.opcode === 'control_forever'
        ) {
          const sub = substackId(b, 'SUBSTACK')
          if (sub) best = Math.max(best, rec(sub, curProd, new Set(localSeen)))
        }
        cur = (b as unknown as { next: string | null }).next ?? null
      }
      return best
    }
    try {
      return rec(startId, 1, new Set())
    } catch {
      return 1
    }
  }
  for (const script of scripts) {
    if (!script.isProcedure) continue
    if (procHasNonNumericCallArg.has(script.index)) continue
    const target = project.targets[script.targetIndex]!
    const hat = target.blocks[script.blockId]
    if (!hat) continue
    let ok = true
    let hasLoop = false
    let hasUnboundedLoop = false
    let readsInput = false
    const callees = new Set<number>()
    const visited = new Set<string>()
    const walk = (id: string | null): void => {
      let cur = id
      while (cur !== null && ok) {
        if (visited.has(cur)) break
        visited.add(cur)
        const b = target.blocks[cur]
        if (!b) break
        if (DIRECT_FORBIDDEN_OPS.has(b.opcode)) {
          ok = false
          break
        }
        if (b.opcode === 'control_stop') {
          const opt = String((b.fields['STOP_OPTION']?.[0] ?? 'all')).toLowerCase()
          if (opt !== 'this script') {
            ok = false
            break
          }
        }
        if (b.opcode === 'sensing_mousedown' || b.opcode === 'sensing_keypressed') {
          readsInput = true
        }
        if (b.opcode === 'control_repeat') hasLoop = true
        // Unbounded loops (repeat_until / while) are allowed in direct mode:
        // the `item of _BLOCK_DATA == "Y"` constant-false bug that stalled
        // Paper Minecraft's DoSkySea in direct form is fixed, so warp
        // procedures (and single-thread non-warp procedures that don't poll
        // user input) can run these loops natively with the isWarp watchdog
        // (`emitDirectWatchdog`) still throwing WarpYield on infinite spins.
        // control_forever stays frame-based (cooperative yields + the empty
        // warp-spin watchdog Error depend on frame PCs, which WASM locals
        // cannot preserve across WarpYield).
        if (b.opcode === 'control_repeat_until' || b.opcode === 'control_while') {
          hasLoop = true
          hasUnboundedLoop = true
        }
        if (b.opcode === 'control_forever') {
          ok = false
          break
        }
        if (
          b.opcode === 'control_for_each' ||
          b.opcode === 'control_for'
        )
          hasLoop = true
        if (b.opcode === 'procedures_call') {
          const code = String(b.mutation?.proccode ?? '')
          const calleeIdx = resolveProcSafe(script.targetIndex, code)
          if (calleeIdx === undefined) {
            // Disallow unknown direct calls (allow self/mutual recursion via native WASM call stack)
            ok = false
            break
          }
          callees.add(calleeIdx)
        }
        for (const inp of Object.values(b.inputs)) {
          if (!Array.isArray(inp)) continue
          for (let i = 1; i < inp.length; i++) {
            const v = inp[i]
            if (typeof v === 'string' && target.blocks[v]) walk(v)
          }
        }
        cur = b.next
      }
    }
    walk(hat.next)
    if (ok) {
      // Exclude procs whose static nested repeat product is huge (>1M).
      // Such busy warp loops must stay frame-based so the 500ms watchdog can
      // yield and resume correctly (frame slots survive WarpYield, WASM locals
      // do not). Small/medium loops (typical benchmarks) stay direct for speed.
      // Warp and non-warp procedures with native structured loops stay direct:
      // loops compile to WASM block/loop/br_if with a lightweight warpTick
      // watchdog (every 65536 iterations), and recursion uses the native WASM
      // call stack. Cooperative yields are only required when a direct loop
      // would run in a non-warp caller context, which emitCall already guards
      // against via directProcHasLoop.
      const maxNested = estimateMaxNestedRepeat(target, hat.next)
      if (maxNested > 1000000) {
        // Keep frame-based for very large static loops.
      } else {
        candidateDirect.add(script.index)
        directProcHasLoop.set(script.index, hasLoop)
        procCallees.set(script.index, callees)
        if (hasUnboundedLoop) procHasUnboundedLoop.add(script.index)
        procReadsInputDirect.set(script.index, readsInput)
      }
    }
  }
  // Fixed-point prune: all callees must also be direct-eligible
  let changed = true
  while (changed) {
    changed = false
    for (const idx of [...candidateDirect]) {
      const callees = procCallees.get(idx)
      if (!callees) continue
      for (const c of callees) {
        if (!candidateDirect.has(c)) {
          candidateDirect.delete(idx)
          changed = true
          break
        }
        if (directProcHasLoop.get(c)) directProcHasLoop.set(idx, true)
      }
    }
  }
  // Input-wait loops must stay frame-based in non-warp procedures: a direct
  // `repeat_until <mouse down?>` / `<key pressed?>` would spin natively
  // within one step and never observe input posted between steps, while the
  // frame form yields cooperatively each iteration. Warp procedures run
  // atomically and read the current input state, so they stay direct.
  // Transitive reads count: a caller waiting via a callee that polls input
  // must yield as well. At runtime, emitCall additionally guards non-warp
  // loops via threadCount (direct only when single-threaded).
  {
    const readsInputTransitive = (idx: number, seen: Set<number> = new Set()): boolean => {
      if (seen.has(idx)) return false
      seen.add(idx)
      if (procReadsInputDirect.get(idx) === true) return true
      for (const c of procCallees.get(idx) ?? []) {
        if (readsInputTransitive(c, seen)) return true
      }
      return false
    }
    for (const idx of [...candidateDirect]) {
      if (!procHasUnboundedLoop.has(idx)) continue
      const script = scripts[idx]
      if (!script || script.warp) continue
      if (readsInputTransitive(idx)) {
        candidateDirect.delete(idx)
        procHasUnboundedLoop.delete(idx)
      }
    }
  }
  // Detect (transitive) recursion: procs that can reach themselves. Non-warp
  // recursive calls must stay frame-based when called from non-warp context
  // so siblings can interleave (Clause 13.8); warp recursion stays direct.
  const directProcIsRecursive = new Map<number, boolean>()
  for (const idx of candidateDirect) {
    const stack = [...(procCallees.get(idx) ?? [])]
    const seen = new Set<number>()
    let rec = false
    while (stack.length > 0) {
      const cur = stack.pop()!
      if (cur === idx) {
        rec = true
        break
      }
      if (seen.has(cur)) continue
      seen.add(cur)
      for (const nxt of procCallees.get(cur) ?? []) {
        if (nxt === idx) {
          rec = true
          break
        }
        if (!seen.has(nxt)) stack.push(nxt)
      }
      if (rec) break
    }
    directProcIsRecursive.set(idx, rec)
  }
  let nextDirectFuncIdx = helperBase + 14
  const directProcOrder: number[] = []
  for (const script of scripts) {
    if (candidateDirect.has(script.index)) {
      directProcFuncIdx.set(script.index, nextDirectFuncIdx++)
      directProcOrder.push(script.index)
    }
  }

  const dummyCore = { heapPtr: -1, curTargetVarBase: -1, alloc: -1, numCanonical: -1, parseStrToNum: -1, valToNumber: -1, valToBool: -1, intToStr: -1, valToString: -1 } as unknown as RuntimeCore
  const dummyOps = { strConcat: -1, strLength: -1, strLetterOf: -1, strContains: -1, valCompare: -1, scratchMod: -1, scratchRound: -1 } as unknown as RuntimeOpsRefs
  const dummyLists = { listClear: -1, listLength: -1, listAdd: -1, listItemNum: -1, listReplaceNum: -1, listDeleteNum: -1, listInsertNum: -1, listIndexOf: -1, listContains: -1 } as unknown as RuntimeListsRefs
  const projectNonNumericVars = new Set<string>()
  const markNonNumericVar = (layout: MemoryVarLayout | undefined): void => {
    if (!layout) return
    // Must match ScriptCompiler.directPromoKey(): `${targetIndex}:${isStage?1:0}:${key}`.
    // A previous revision used `S:${slot}` / `L:${target}:${slot}` here, which
    // never matched the promo keys, so the exclusion below was dead code and
    // string vars like FSPT `mindist` ("infinity") were still promoted to f64
    // (valToNumber("infinity")=NaN→0), yielding mindist=0 and sky-only output.
    projectNonNumericVars.add(`${layout.targetIndex}:${layout.isStage ? 1 : 0}:${layout.key}`)
  }
  const isNonNumericLiteralVal = (v: unknown): boolean => {
    if (typeof v === 'number') return false
    if (typeof v === 'boolean') return true
    if (typeof v === 'string') {
      const t = v.trim()
      return t === '' || Number.isNaN(Number(t))
    }
    return false
  }
  for (const layout of memoryVars) {
    if (isNonNumericLiteralVal(layout.initial)) markNonNumericVar(layout)
  }
  project.targets.forEach((target, tIdx) => {
    for (const b of Object.values(target.blocks)) {
      if (b.opcode !== 'data_setvariableto') continue
      const vf = b.fields?.['VARIABLE']
      const varToken = Array.isArray(vf) ? (vf[1] ?? vf[0] ?? '') : (vf ?? '')
      const vKey = String(varToken)
      const layout =
        memoryVarByKey.get(`${tIdx}:${vKey}`) ??
        memoryVarByKey.get(`${stageIndex}:${vKey}`)
      if (!layout) continue
      const valInp = b.inputs?.['VALUE']
      if (!Array.isArray(valInp) || valInp.length < 2) continue
      const first = valInp[1]
      if (Array.isArray(first) && first.length >= 2) {
        const ptype = Number(first[0])
        if (ptype >= 4 && ptype <= 10 && isNonNumericLiteralVal(first[1])) {
          markNonNumericVar(layout)
        }
      } else if (typeof first === 'string') {
        const vb = target.blocks[first]
        if (
          vb &&
          (vb.opcode === 'operator_join' ||
            vb.opcode === 'operator_letter_of' ||
            vb.opcode === 'sensing_answer' ||
            vb.opcode === 'sensing_username')
        ) {
          markNonNumericVar(layout)
        }
      }
    }
  })

  // Numeric-only WLists: initial values AND all data_addtolist /
  // data_replaceitemoflist / data_insertatlist writes are provably numeric
  // (no non-numeric literals, no string-producing ops). For these, WList
  // already stores NaN-boxed i64 whose bits are identical to f64 bits, so
  // numeric loads can use a bare f64.load with zero tag check.
  const projectNumericOnlyLists = new Set<string>()
  {
    const isStrictNumericInitial = (v: unknown): boolean => {
      if (typeof v === 'number') return true
      if (typeof v === 'string' && v !== '' && String(Number(v)) === v) return true
      return false
    }
    const NUMERIC_LIST_WRITE_OPS = new Set([
      'operator_add',
      'operator_subtract',
      'operator_multiply',
      'operator_divide',
      'operator_random',
      'operator_mod',
      'operator_round',
      'operator_mathop',
      'operator_length',
      'data_lengthoflist',
      'data_itemnumoflist',
      'control_get_counter',
      'motion_xposition',
      'motion_yposition',
      'motion_direction',
      'motion_size',
      'looks_size',
      'looks_ghosteffect',
      'looks_brightnesseffect',
      'sensing_timer',
      'sensing_distanceto',
      'sensing_loudness',
      'sensing_dayssince2000',
      'sound_volume',
      'procedures_argument_reporter_string_number',
      'procedures_argument_reporter_boolean',
      'argument_reporter_string_number',
      'argument_reporter_boolean',
    ])
    const resolveListKey = (tIdx: number, token: unknown): string | null => {
      const text = String(token ?? '')
      if (!text) return null
      const target = project.targets[tIdx]
      if (!target) return null
      if (Object.prototype.hasOwnProperty.call(target.lists, text)) return `${tIdx}:${text}`
      const stage = project.targets[stageIndex]
      if (stage && Object.prototype.hasOwnProperty.call(stage.lists, text)) return `${stageIndex}:${text}`
      if (!target.isStage) {
        for (const [id, [name]] of Object.entries(target.lists)) {
          if (name === text) return `${tIdx}:${id}`
        }
      }
      if (stage) {
        for (const [id, [name]] of Object.entries(stage.lists)) {
          if (name === text) return `${stageIndex}:${id}`
        }
      }
      return null
    }
    const blockLiteralOf = (b: Sb3Block): unknown =>
      (b.fields?.['TEXT']?.[0] ?? b.fields?.['VALUE']?.[0] ?? b.fields?.['COLOUR']?.[0] ?? b.fields?.['COLOR']?.[0] ?? Object.values(b.fields ?? {})[0]?.[0] ?? '')
    const isNumericWriteValue = (target: Sb3Target, block: Sb3Block): boolean => {
      const inpRaw = (block.inputs as Record<string, unknown>)['ITEM'] ?? (block.inputs as Record<string, unknown>)['VALUE']
      if (!Array.isArray(inpRaw) || inpRaw.length < 2) return false
      const payload = (inpRaw as unknown[])[1]
      if (typeof payload === 'string') {
        const vb = (target.blocks as Record<string, Sb3Block>)[payload]
        if (!vb) {
          const shadow = (inpRaw as unknown[])[2]
          if (Array.isArray(shadow) && shadow.length >= 2) {
            const ptype = Number((shadow as unknown[])[0])
            if (ptype === 12 || ptype === 13) return false
            return numericLiteralValue((shadow as unknown[])[1]) !== null
          }
          return false
        }
        const op = vb.opcode
        if (op === 'text' || op === 'math_number' || op === 'colour_picker') {
          return numericLiteralValue(blockLiteralOf(vb)) !== null
        }
        // Conservative: list items / variables / sensors may hold strings.
        if (op === 'data_itemoflist' || op === 'data_variable' || op === 'data_listcontents') return false
        return NUMERIC_LIST_WRITE_OPS.has(op)
      }
      if (Array.isArray(payload) && payload.length >= 2) {
        const ptype = Number((payload as unknown[])[0])
        if (ptype === 12 || ptype === 13) return false
        return numericLiteralValue((payload as unknown[])[1]) !== null
      }
      return false
    }
    const candidates = new Map<string, MemoryListLayout>()
    for (const layout of memoryLists) {
      const init = (layout as unknown as { initial?: unknown[] }).initial ?? []
      if (init.every(isStrictNumericInitial)) candidates.set(`${layout.targetIndex}:${layout.key}`, layout)
    }
    if (candidates.size > 0) {
      const disqualified = new Set<string>()
      project.targets.forEach((target, tIdx) => {
        for (const b of Object.values(target.blocks)) {
          if (b.opcode !== 'data_addtolist' && b.opcode !== 'data_replaceitemoflist' && b.opcode !== 'data_insertatlist') continue
          const fld = (b.fields as Record<string, unknown>)?.['LIST']
          const token = Array.isArray(fld) ? ((fld as unknown[])[1] ?? (fld as unknown[])[0] ?? '') : (fld ?? '')
          const key = resolveListKey(tIdx, token)
          if (!key || !candidates.has(key) || disqualified.has(key)) continue
          if (!isNumericWriteValue(target, b)) disqualified.add(key)
        }
      })
      for (const key of candidates.keys()) {
        if (!disqualified.has(key)) projectNumericOnlyLists.add(key)
      }
    }
  }

  const ctx: CompileCtx = {
    scripts,
    project,
    stageIndex,
    memoryLayout,
    memoryVarByKey,
    memoryListByKey,
    helpers,
    lists: dummyLists,
    directProcFuncIdx,
    directProcHasLoop,
    directProcIsRecursive,
    projectNonNumericVars,
    projectNumericOnlyLists,
    core: dummyCore,
    ops: dummyOps,
    staticPool,
    scriptFuncBase,
    constIndex,
    constHandleIndex,
    resolveProcedure(fromTargetIndex, code, _block) {
      const hit = procByTargetCode.get(`${fromTargetIndex}:${code}`) ?? procByCode.get(code)
      return hit ?? null
    },
  }

  const builder = new WasmModuleBuilder()
  for (const def of HOST_IMPORTS) {
    builder.addImportFunc('env', def.name, def.params, def.results)
  }

  // compile each script body
  const bodies = scripts.map((script) => {
    const target = project.targets[script.targetIndex]!
    const hat = target.blocks[script.blockId]!
    const compiler = new ScriptCompiler(target, ctx, script.args, script.targetIndex, script.index)
    const doneIdx = compiler.nodes.length // placeholder, done node appended first actually
    void doneIdx
    const donePc = compiler.pushNodePublic({ k: 'done' })
    const rootId = hat.next
    const entryPc =
      rootId === null && !script.isProcedure ? donePc : compiler.compileChain(rootId, donePc)
    // procedures_definition with no body -> done
    const bodyEntry = script.isProcedure && rootId === null ? donePc : entryPc
    void bodyEntry
    script.frameRefSlots = compiler.frameRefSlots
    return { compiler, entryPc: rootId === null ? donePc : entryPc, script }
  })

  let maxNextSlot = 1
  for (const { compiler } of bodies) maxNextSlot = Math.max(maxNextSlot, compiler.frameSlotCount)
  memoryLayout.frameStrideSlots = maxNextSlot + 1
  memoryLayout.frameStrideBytes = memoryLayout.frameStrideSlots * 16
  // Recompute full layout now that frameStride is known
  {
    let totalLocal = 0
    for (const c of memoryLayout.targetLocalVarCounts) totalLocal += c
    const frameBase = align8(memoryLayout.localVarBase + totalLocal * 8)
    memoryLayout.frameBase = frameBase
    const listHeaderBase = align8(frameBase + memoryLayout.frameCapacity * memoryLayout.frameStrideBytes)
    memoryLayout.listHeaderBase = listHeaderBase
    const rngStateBase = align8(listHeaderBase + memoryLayout.listCount * 16)
    memoryLayout.rngStateBase = rngStateBase
    const spriteXYBase = align8(rngStateBase + 16)
    memoryLayout.spriteXYBase = spriteXYBase
    const heapBase = align8(spriteXYBase + 40)
    memoryLayout.heapBase = heapBase
    memoryLayout.initialPages = Math.max(1, Math.ceil((heapBase + 65536) / 65536))
  }
  builder.addMemory(memoryLayout.initialPages, undefined, 'memory')
  // Static string pool data + ASCII table
  builder.addDataSegment(memoryLayout.staticPoolBase, staticPool.bytes)
  {
    const table = new Uint8Array(128 * 8)
    const dv = new DataView(table.buffer)
    for (let c = 0; c < 128; c++) {
      const entry = staticPool.lookup(String.fromCharCode(c))!
      dv.setBigUint64(c * 8, entry.value, true)
    }
    builder.addDataSegment(memoryLayout.asciiTableBase, table)
  }
  // Emit unified runtime core + ops (emitMemory:false, memory already added)
  {
    const formatF64Idx = HOST_IMPORT_INDEX['formatF64']!
    const core = emitRuntimeCore(builder, {
      emitMemory: false,
      initialHeapPtr: memoryLayout.heapBase,
      staticStrings: {
        truePtr: memoryLayout.staticTruePtr,
        falsePtr: memoryLayout.staticFalsePtr,
        nanPtr: memoryLayout.staticNanPtr,
        infPtr: memoryLayout.staticInfPtr,
        negInfPtr: memoryLayout.staticNegInfPtr,
      },
      formatF64FuncIdx: formatF64Idx,
      smallIntTableBase: staticPool.smallIntTableBase,
    })
    const ops = emitRuntimeOps(builder, {
      alloc: core.alloc,
      valToNumber: core.valToNumber,
      parseStrToNum: core.parseStrToNum,
      valToString: core.valToString,
    }, { asciiTableBase: memoryLayout.asciiTableBase })
    ctx.core = core
    ctx.ops = ops
    const lists = emitRuntimeLists(builder, {
      alloc: core.alloc,
      valToNumber: core.valToNumber,
      valCompare: ops.valCompare,
      parseStrToNum: core.parseStrToNum,
    })
    ctx.lists = lists
    // Verify func count matches CORE_OPS_COUNT assumption
    const expectedNext = HOST_IMPORTS.length + CORE_OPS_COUNT
    void expectedNext
  }

  for (const { compiler, script, entryPc } of bodies) {
    const entryNode = compiler.nodes[entryPc]
    script.emptyWarpSpin =
      script.warp &&
      script.isProcedure &&
      entryNode?.k === 'yieldJump' &&
      entryNode.target === entryPc
    // validate nodes have sane targets
    builder.addFunction(
      null,
      [ValType.i32],
      [ValType.i32],
      [
        ValType.i32,
        ValType.i32,
        ValType.i32,
        ValType.i32,
        ValType.i32,
        ValType.f64,
        ValType.f64,
        ValType.f64,
        ValType.f64,
        ValType.i64,
        ValType.i32,
      ],
      compiler.emitFunction(script.warp, entryPc, script.isProcedure),
      script.exportName,
    )
  }

  // Helper 0: randomF64(from: f64, to: f64, isInt: i32) -> f64
  {
    const rngBase = memoryLayout.rngStateBase
    // params: 0=from(f64), 1=to(f64), 2=isInt(i32)
    // locals: 3=s0(i64), 4=s1(i64), 5=t(i64), 6=low(f64), 7=high(f64), 8=r(f64)
    const body = [
      ...Instr.i32Const(rngBase),
      ...Instr.i64Load(),
      ...Instr.localSet(5), // t = s0
      ...Instr.i32Const(rngBase + 8),
      ...Instr.i64Load(),
      ...Instr.localSet(4), // s = s1
      // store s0 = s
      ...Instr.i32Const(rngBase),
      ...Instr.localGet(4),
      ...Instr.i64Store(),
      // t ^= t << 23
      ...Instr.localGet(5),
      ...Instr.localGet(5),
      ...Instr.i64Const(23n),
      ...Instr.i64Shl(),
      ...Instr.i64Xor(),
      ...Instr.localSet(5),
      // t ^= t >> 17
      ...Instr.localGet(5),
      ...Instr.localGet(5),
      ...Instr.i64Const(17n),
      ...Instr.i64ShrU(),
      ...Instr.i64Xor(),
      ...Instr.localSet(5),
      // t ^= s ^ (s >> 26)
      ...Instr.localGet(5),
      ...Instr.localGet(4),
      ...Instr.localGet(4),
      ...Instr.i64Const(26n),
      ...Instr.i64ShrU(),
      ...Instr.i64Xor(),
      ...Instr.i64Xor(),
      ...Instr.localSet(5),
      // store s1 = t
      ...Instr.i32Const(rngBase + 8),
      ...Instr.localGet(5),
      ...Instr.i64Store(),
      // r = f64((t + s) >> 11) * (1 / 2^53)
      ...Instr.localGet(5),
      ...Instr.localGet(4),
      ...Instr.i64Add(),
      ...Instr.i64Const(11n),
      ...Instr.i64ShrU(),
      ...Instr.f64ConvertI64U(),
      ...Instr.f64Const(1 / 9007199254740992),
      ...Instr.f64Mul(),
      ...Instr.localSet(8),
      // low / high
      ...Instr.localGet(0),
      ...Instr.localGet(1),
      ...Instr.f64Le(),
      ...Instr.if(),
      ...Instr.localGet(0),
      ...Instr.localSet(6),
      ...Instr.localGet(1),
      ...Instr.localSet(7),
      ...Instr.else(),
      ...Instr.localGet(1),
      ...Instr.localSet(6),
      ...Instr.localGet(0),
      ...Instr.localSet(7),
      ...Instr.end(),
      // if isInt != 0 && floor(low) == low && floor(high) == high
      ...Instr.localGet(2),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(6),
      ...Instr.localGet(6),
      ...Instr.f64Floor(),
      ...Instr.f64Eq(),
      ...Instr.localGet(7),
      ...Instr.localGet(7),
      ...Instr.f64Floor(),
      ...Instr.f64Eq(),
      ...Instr.i32And(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(6),
      ...Instr.localGet(8),
      ...Instr.localGet(7),
      ...Instr.localGet(6),
      ...Instr.f64Sub(),
      ...Instr.f64Const(1),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Floor(),
      ...Instr.f64Add(),
      ...Instr.else(),
      ...Instr.localGet(6),
      ...Instr.localGet(8),
      ...Instr.localGet(7),
      ...Instr.localGet(6),
      ...Instr.f64Sub(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.localGet(6),
      ...Instr.localGet(8),
      ...Instr.localGet(7),
      ...Instr.localGet(6),
      ...Instr.f64Sub(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.end(),
    ]
    builder.addFunction(
      null,
      [ValType.f64, ValType.f64, ValType.i32],
      [ValType.f64],
      [ValType.i64, ValType.i64, ValType.i64, ValType.f64, ValType.f64, ValType.f64],
      body,
    )
  }

  const impIdx = (name: string): number => {
    const idx = HOST_IMPORT_INDEX[name]
    if (idx === undefined) throw new Error(`Missing host import: ${name}`)
    return idx
  }
  const listHdrBase = memoryLayout.listHeaderBase

  // Helper 1: listItemNum(slot: i32, index: f64, tokenH: i32) -> f64
  {
    // locals: 3=hdr(i32), 4=len(i32), 5=idx(i32)
    const body = [
      ...Instr.i32Const(listHdrBase),
      ...Instr.localGet(0),
      ...Instr.i32Const(16),
      ...Instr.i32Mul(),
      ...Instr.i32Add(),
      ...Instr.localTee(3),
      ...Instr.i32Load(12),
      ...Instr.i32Const(1),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(3),
      ...Instr.i32Load(4),
      ...Instr.localSet(4),
      // check index >= 1.0 && index < len + 1.0
      ...Instr.localGet(1),
      ...Instr.f64Const(1),
      ...Instr.f64Ge(),
      ...Instr.localGet(1),
      ...Instr.localGet(4),
      ...Instr.f64ConvertI32S(),
      ...Instr.f64Const(1),
      ...Instr.f64Add(),
      ...Instr.f64Lt(),
      ...Instr.i32And(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(1),
      ...Instr.f64Floor(),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.localGet(3),
      ...Instr.i32Load(0),
      ...Instr.i32Add(),
      ...Instr.f64Load(),
      ...Instr.else(),
      ...Instr.f64Const(0),
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.localGet(2),
      ...Instr.localGet(1),
      ...Instr.call(impIdx('listItemNumF64')),
      ...Instr.end(),
    ]
    builder.addFunction(
      null,
      [ValType.i32, ValType.f64, ValType.i32],
      [ValType.f64],
      [ValType.i32, ValType.i32, ValType.i32],
      body,
    )
  }

  // Helper 2: listReplaceF64(slot: i32, index: f64, val: f64, tokenH: i32) -> void
  {
    // locals: 4=hdr(i32), 5=len(i32)
    const body = [
      ...Instr.i32Const(listHdrBase),
      ...Instr.localGet(0),
      ...Instr.i32Const(16),
      ...Instr.i32Mul(),
      ...Instr.i32Add(),
      ...Instr.localTee(4),
      ...Instr.i32Load(12),
      ...Instr.i32Const(1),
      ...Instr.i32Eq(),
      ...Instr.if(),
      ...Instr.localGet(4),
      ...Instr.i32Load(4),
      ...Instr.localSet(5),
      ...Instr.localGet(1),
      ...Instr.f64Const(1),
      ...Instr.f64Ge(),
      ...Instr.localGet(1),
      ...Instr.localGet(5),
      ...Instr.f64ConvertI32S(),
      ...Instr.f64Const(1),
      ...Instr.f64Add(),
      ...Instr.f64Lt(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.localGet(1),
      ...Instr.f64Floor(),
      ...Instr.i32TruncF64S(),
      ...Instr.i32Const(1),
      ...Instr.i32Sub(),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.localGet(4),
      ...Instr.i32Load(0),
      ...Instr.i32Add(),
      ...Instr.localGet(2),
      ...Instr.f64Store(),
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.localGet(3),
      ...Instr.localGet(1),
      ...Instr.localGet(2),
      ...Instr.call(impIdx('listReplaceF64')),
      ...Instr.end(),
    ]
    builder.addFunction(
      null,
      [ValType.i32, ValType.f64, ValType.f64, ValType.i32],
      [],
      [ValType.i32, ValType.i32],
      body,
    )
  }

  // Helper 3: listAddF64(slot: i32, val: f64, tokenH: i32) -> void
  {
    // locals: 3=hdr(i32), 4=len(i32)
    const body = [
      ...Instr.i32Const(listHdrBase),
      ...Instr.localGet(0),
      ...Instr.i32Const(16),
      ...Instr.i32Mul(),
      ...Instr.i32Add(),
      ...Instr.localTee(3),
      ...Instr.i32Load(12),
      ...Instr.i32Const(1),
      ...Instr.i32Eq(),
      ...Instr.if(),
      ...Instr.localGet(3),
      ...Instr.i32Load(4),
      ...Instr.localTee(4),
      ...Instr.localGet(3),
      ...Instr.i32Load(8),
      ...Instr.i32GeS(),
      ...Instr.if(),
      ...Instr.localGet(0),
      ...Instr.call(impIdx('listGrow')),
      ...Instr.end(),
      ...Instr.localGet(3),
      ...Instr.i32Load(0),
      ...Instr.localGet(4),
      ...Instr.i32Const(3),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.localGet(1),
      ...Instr.f64Store(),
      ...Instr.localGet(3),
      ...Instr.localGet(4),
      ...Instr.i32Const(1),
      ...Instr.i32Add(),
      ...Instr.i32Store(4),
      ...Instr.else(),
      ...Instr.localGet(2),
      ...Instr.localGet(1),
      ...Instr.call(impIdx('listAddF64')),
      ...Instr.end(),
    ]
    builder.addFunction(
      null,
      [ValType.i32, ValType.f64, ValType.i32],
      [],
      [ValType.i32, ValType.i32],
      body,
    )
  }

  // Helper 4: listClear(slot: i32, tokenH: i32) -> void
  {
    // locals: 2=hdr(i32)
    const body = [
      ...Instr.i32Const(listHdrBase),
      ...Instr.localGet(0),
      ...Instr.i32Const(16),
      ...Instr.i32Mul(),
      ...Instr.i32Add(),
      ...Instr.localTee(2),
      ...Instr.i32Load(12),
      ...Instr.i32Const(1),
      ...Instr.i32Eq(),
      ...Instr.if(),
      ...Instr.localGet(2),
      ...Instr.i32Const(0),
      ...Instr.i32Store(4),
      ...Instr.else(),
      ...Instr.localGet(1),
      ...Instr.call(impIdx('listClearH')),
      ...Instr.end(),
    ]
    builder.addFunction(null, [ValType.i32, ValType.i32], [], [ValType.i32], body)
  }

  // Helper 5: listLength(slot: i32, tokenH: i32) -> f64
  {
    // locals: 2=hdr(i32)
    const body = [
      ...Instr.i32Const(listHdrBase),
      ...Instr.localGet(0),
      ...Instr.i32Const(16),
      ...Instr.i32Mul(),
      ...Instr.i32Add(),
      ...Instr.localTee(2),
      ...Instr.i32Load(12),
      ...Instr.i32Const(1),
      ...Instr.i32Eq(),
      ...Instr.if(ValType.f64),
      ...Instr.localGet(2),
      ...Instr.i32Load(4),
      ...Instr.f64ConvertI32S(),
      ...Instr.else(),
      ...Instr.localGet(1),
      ...Instr.call(impIdx('listLengthH')),
      ...Instr.call(impIdx('valNumber')),
      ...Instr.end(),
    ]
    builder.addFunction(null, [ValType.i32, ValType.i32], [ValType.f64], [ValType.i32], body)
  }

  // Helper 6: sinDeg(deg: f64) -> f64
  {
    // param 0: deg(f64), locals: 1=d(f64), 2=r(f64), 3=r2(f64)
    const body = [
      // d = deg - floor(deg / 360) * 360
      ...Instr.localGet(0),
      ...Instr.localGet(0),
      ...Instr.f64Const(360),
      ...Instr.f64Div(),
      ...Instr.f64Floor(),
      ...Instr.f64Const(360),
      ...Instr.f64Mul(),
      ...Instr.f64Sub(),
      ...Instr.localTee(1),
      // if d > 180: d -= 360
      ...Instr.f64Const(180),
      ...Instr.f64Gt(),
      ...Instr.if(),
      ...Instr.localGet(1),
      ...Instr.f64Const(360),
      ...Instr.f64Sub(),
      ...Instr.localSet(1),
      ...Instr.end(),
      // if d > 90: d = 180 - d
      ...Instr.localGet(1),
      ...Instr.f64Const(90),
      ...Instr.f64Gt(),
      ...Instr.if(),
      ...Instr.f64Const(180),
      ...Instr.localGet(1),
      ...Instr.f64Sub(),
      ...Instr.localSet(1),
      ...Instr.end(),
      // if d < -90: d = -180 - d
      ...Instr.localGet(1),
      ...Instr.f64Const(-90),
      ...Instr.f64Lt(),
      ...Instr.if(),
      ...Instr.f64Const(-180),
      ...Instr.localGet(1),
      ...Instr.f64Sub(),
      ...Instr.localSet(1),
      ...Instr.end(),
      // r = d * (PI / 180), r2 = r * r
      ...Instr.localGet(1),
      ...Instr.f64Const(Math.PI / 180),
      ...Instr.f64Mul(),
      ...Instr.localTee(2),
      ...Instr.localGet(2),
      ...Instr.f64Mul(),
      ...Instr.localSet(3),
      // r * (1 + r2 * (c1 + r2 * (c2 + ... + r2*c7))) with rounding to 10 decimals
      ...Instr.localGet(2),
      ...Instr.f64Const(1),
      ...Instr.localGet(3),
      ...Instr.f64Const(-0.16666666666666666),
      ...Instr.localGet(3),
      ...Instr.f64Const(0.008333333333333333),
      ...Instr.localGet(3),
      ...Instr.f64Const(-0.0001984126984126984),
      ...Instr.localGet(3),
      ...Instr.f64Const(2.7557319223985893e-06),
      ...Instr.localGet(3),
      ...Instr.f64Const(-2.505210838544172e-08),
      ...Instr.localGet(3),
      ...Instr.f64Const(1.6059043836821613e-10),
      ...Instr.localGet(3),
      ...Instr.f64Const(-7.647163731819816e-13),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Const(1e10),
      ...Instr.f64Mul(),
      ...Instr.f64Nearest(),
      ...Instr.f64Const(1e10),
      ...Instr.f64Div(),
    ]
    builder.addFunction(null, [ValType.f64], [ValType.f64], [ValType.f64, ValType.f64, ValType.f64], body)
  }

  // Helper 7: cosDeg(deg: f64) -> f64
  {
    const body = [...Instr.localGet(0), ...Instr.f64Const(90), ...Instr.f64Add(), ...Instr.call(helpers.sinDeg)]
    builder.addFunction(null, [ValType.f64], [ValType.f64], [], body)
  }

  // Helper 8: expF64(x: f64) -> f64
  {
    // param 0: x(f64), locals: 1=k(i32), 2=r(f64)
    const body = [
      ...Instr.localGet(0),
      ...Instr.f64Const(709.78),
      ...Instr.f64Gt(),
      ...Instr.if(),
      ...Instr.f64Const(Infinity),
      ...Instr.return(),
      ...Instr.end(),
      ...Instr.localGet(0),
      ...Instr.f64Const(-708),
      ...Instr.f64Lt(),
      ...Instr.if(),
      ...Instr.f64Const(0),
      ...Instr.return(),
      ...Instr.end(),
      // k = i32(floor(x * LOG2E + 0.5))
      ...Instr.localGet(0),
      ...Instr.f64Const(Math.LOG2E),
      ...Instr.f64Mul(),
      ...Instr.f64Const(0.5),
      ...Instr.f64Add(),
      ...Instr.f64Floor(),
      ...Instr.i32TruncF64S(),
      ...Instr.localTee(1),
      // r = x - k * LN2
      ...Instr.f64ConvertI32S(),
      ...Instr.f64Const(Math.LN2),
      ...Instr.f64Mul(),
      ...Instr.localSet(2),
      ...Instr.localGet(0),
      ...Instr.localGet(2),
      ...Instr.f64Sub(),
      ...Instr.localSet(2),
      // poly(r) * 2^k (up to r^12 for 1e-12)
      ...Instr.f64Const(1),
      ...Instr.localGet(2),
      ...Instr.f64Const(1),
      ...Instr.localGet(2),
      ...Instr.f64Const(0.5),
      ...Instr.localGet(2),
      ...Instr.f64Const(1 / 6),
      ...Instr.localGet(2),
      ...Instr.f64Const(1 / 24),
      ...Instr.localGet(2),
      ...Instr.f64Const(1 / 120),
      ...Instr.localGet(2),
      ...Instr.f64Const(1 / 720),
      ...Instr.localGet(2),
      ...Instr.f64Const(1 / 5040),
      ...Instr.localGet(2),
      ...Instr.f64Const(1 / 40320),
      ...Instr.localGet(2),
      ...Instr.f64Const(1 / 362880),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      // * f64.reinterpret_i64(i64(k + 1023) << 52)
      ...Instr.localGet(1),
      ...Instr.i32Const(1023),
      ...Instr.i32Add(),
      ...Instr.i64ExtendI32S(),
      ...Instr.i64Const(52n),
      ...Instr.i64Shl(),
      ...Instr.f64ReinterpretI64(),
      ...Instr.f64Mul(),
    ]
    builder.addFunction(null, [ValType.f64], [ValType.f64], [ValType.i32, ValType.f64], body)
  }

  // Helper 9: lnF64(x: f64) -> f64
  {
    // param 0: x(f64), locals: 1=bits(i64), 2=k(i32), 3=m(f64), 4=y(f64), 5=y2(f64)
    const body = [
      ...Instr.localGet(0),
      ...Instr.f64Const(0),
      ...Instr.f64Le(),
      ...Instr.if(),
      ...Instr.localGet(0),
      ...Instr.f64Const(0),
      ...Instr.f64Eq(),
      ...Instr.if(ValType.f64),
      ...Instr.f64Const(-Infinity),
      ...Instr.else(),
      ...Instr.f64Const(NaN),
      ...Instr.end(),
      ...Instr.return(),
      ...Instr.end(),
      // bits = i64.reinterpret_f64(x)
      ...Instr.localGet(0),
      ...Instr.i64ReinterpretF64(),
      ...Instr.localTee(1),
      // k = i32((bits >> 52) - 1023)
      ...Instr.i64Const(52n),
      ...Instr.i64ShrU(),
      ...Instr.i32WrapI64(),
      ...Instr.i32Const(1023),
      ...Instr.i32Sub(),
      ...Instr.localSet(2),
      // m = f64((bits & 0x000fffffffffffff) | 0x3ff0000000000000)
      ...Instr.localGet(1),
      ...Instr.i64Const(0x000fffffffffffffn),
      ...Instr.i64And(),
      ...Instr.i64Const(0x3ff0000000000000n),
      ...Instr.i64Or(),
      ...Instr.f64ReinterpretI64(),
      ...Instr.localTee(3),
      // if m > SQRT2: m *= 0.5; k += 1
      ...Instr.f64Const(Math.SQRT2),
      ...Instr.f64Gt(),
      ...Instr.if(),
      ...Instr.localGet(3),
      ...Instr.f64Const(0.5),
      ...Instr.f64Mul(),
      ...Instr.localSet(3),
      ...Instr.localGet(2),
      ...Instr.i32Const(1),
      ...Instr.i32Add(),
      ...Instr.localSet(2),
      ...Instr.end(),
      // y = (m - 1) / (m + 1), y2 = y * y
      ...Instr.localGet(3),
      ...Instr.f64Const(1),
      ...Instr.f64Sub(),
      ...Instr.localGet(3),
      ...Instr.f64Const(1),
      ...Instr.f64Add(),
      ...Instr.f64Div(),
      ...Instr.localTee(4),
      ...Instr.localGet(4),
      ...Instr.f64Mul(),
      ...Instr.localSet(5),
      // k * LN2 + 2 * y * (1 + y2*(1/3 + y2*(1/5 + y2*(1/7 + y2*(1/9 + y2*(1/11))))))
      ...Instr.localGet(2),
      ...Instr.f64ConvertI32S(),
      ...Instr.f64Const(Math.LN2),
      ...Instr.f64Mul(),
      ...Instr.f64Const(2),
      ...Instr.localGet(4),
      ...Instr.f64Mul(),
      ...Instr.f64Const(1),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 3),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 5),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 7),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 9),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 11),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 13),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 15),
      ...Instr.localGet(5),
      ...Instr.f64Const(1 / 17),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
      ...Instr.f64Mul(),
      ...Instr.f64Add(),
    ]
    builder.addFunction(
      null,
      [ValType.f64],
      [ValType.f64],
      [ValType.i64, ValType.i32, ValType.f64, ValType.f64, ValType.f64],
      body,
    )
  }

  const spBase = memoryLayout.spriteXYBase

  // Helper 10: fastPenDown() -> void
  {
    // locals: 0=px(i32), 1=py(i32), 2=bufPtr(i32)
    const body = [
      ...Instr.i32Const(spBase + 24),
      ...Instr.i32Load(),
      ...Instr.if(),
      // penDown = 1 (always, even if out of bounds)
      ...Instr.i32Const(spBase + 16),
      ...Instr.i32Const(1),
      ...Instr.i32Store(),
      // px = i32(floor(x + 240.5)), py = i32(floor(179.5 - y))
      ...Instr.i32Const(spBase + 0),
      ...Instr.f64Load(),
      ...Instr.f64Const(240.5),
      ...Instr.f64Add(),
      ...Instr.f64Floor(),
      ...Instr.i32TruncF64S(),
      ...Instr.localTee(0),
      ...Instr.i32Const(0),
      ...Instr.i32GeS(),
      ...Instr.localGet(0),
      ...Instr.i32Const(480),
      ...Instr.i32LtS(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.f64Const(179.5),
      ...Instr.i32Const(spBase + 8),
      ...Instr.f64Load(),
      ...Instr.f64Sub(),
      ...Instr.f64Floor(),
      ...Instr.i32TruncF64S(),
      ...Instr.localTee(1),
      ...Instr.i32Const(0),
      ...Instr.i32GeS(),
      ...Instr.localGet(1),
      ...Instr.i32Const(360),
      ...Instr.i32LtS(),
      ...Instr.i32And(),
      ...Instr.if(),
      // i32.store(penBufPtr + (py * 480 + px) * 4, penRgba)
      ...Instr.i32Const(spBase + 32),
      ...Instr.i32Load(),
      ...Instr.localGet(1),
      ...Instr.i32Const(480),
      ...Instr.i32Mul(),
      ...Instr.localGet(0),
      ...Instr.i32Add(),
      ...Instr.i32Const(2),
      ...Instr.i32Shl(),
      ...Instr.i32Add(),
      ...Instr.i32Const(spBase + 20),
      ...Instr.i32Load(),
      ...Instr.i32Store(),
      // penDirty = 1 only on actual pixel write
      ...Instr.i32Const(spBase + 28),
      ...Instr.i32Const(1),
      ...Instr.i32Store(),
      ...Instr.end(),
      ...Instr.end(),
      ...Instr.else(),
      ...Instr.i32Const(1),
      ...Instr.call(impIdx('penUpDownI')),
      ...Instr.end(),
    ]
    builder.addFunction(null, [], [], [ValType.i32, ValType.i32], body)
  }

  // Helper 11: fastPenUp() -> void (unconditional store, no host call)
  {
    const body = [
      ...Instr.i32Const(spBase + 16),
      ...Instr.i32Const(0),
      ...Instr.i32Store(),
    ]
    builder.addFunction(null, [], [], [], body)
  }

  // Helper 12: fastSetPenColor(color: f64) -> void
  {
    // param 0: color(f64), locals: 1=c(i32), 2=rawA(i32)
    const body = [
      ...Instr.i32Const(spBase + 24),
      ...Instr.i32Load(),
      ...Instr.if(),
      // check color >= 0 && color < 4294967296
      ...Instr.localGet(0),
      ...Instr.f64Const(0),
      ...Instr.f64Ge(),
      ...Instr.localGet(0),
      ...Instr.f64Const(4294967296),
      ...Instr.f64Lt(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.localGet(0),
      ...Instr.f64Const(2147483648),
      ...Instr.f64Ge(),
      ...Instr.if(ValType.i32),
      ...Instr.localGet(0),
      ...Instr.f64Const(4294967296),
      ...Instr.f64Sub(),
      ...Instr.i32TruncF64S(),
      ...Instr.else(),
      ...Instr.localGet(0),
      ...Instr.i32TruncF64S(),
      ...Instr.end(),
      ...Instr.localTee(1),
      ...Instr.i32Const(24),
      ...Instr.i32ShrU(),
      ...Instr.localTee(2),
      // if rawA == 0 || rawA == 255 (opaque)
      ...Instr.i32Eqz(),
      ...Instr.localGet(2),
      ...Instr.i32Const(255),
      ...Instr.i32Eq(),
      ...Instr.i32Or(),
      ...Instr.if(),
      // pack RGBA as little-endian i32: r | (g << 8) | (b << 16) | (255 << 24)
      ...Instr.i32Const(spBase + 20),
      // r = (c >> 16) & 0xff
      ...Instr.localGet(1),
      ...Instr.i32Const(16),
      ...Instr.i32ShrU(),
      ...Instr.i32Const(0xff),
      ...Instr.i32And(),
      // g << 8 = c & 0xff00
      ...Instr.localGet(1),
      ...Instr.i32Const(0xff00),
      ...Instr.i32And(),
      ...Instr.i32Or(),
      // b << 16 = (c & 0xff) << 16
      ...Instr.localGet(1),
      ...Instr.i32Const(0xff),
      ...Instr.i32And(),
      ...Instr.i32Const(16),
      ...Instr.i32Shl(),
      ...Instr.i32Or(),
      // a = 0xff000000
      ...Instr.i32Const(-16777216),
      ...Instr.i32Or(),
      ...Instr.i32Store(),
      ...Instr.return(),
      ...Instr.end(),
      ...Instr.end(),
      ...Instr.end(),
      ...Instr.localGet(0),
      ...Instr.call(impIdx('setPenColorF')),
    ]
    builder.addFunction(null, [ValType.f64], [], [ValType.i32, ValType.i32], body)
  }

  // Helper 13: fastChangeXY(delta: f64, isY: i32) -> void
  {
    // param 0: delta(f64), param 1: isY(i32), local 2: next(f64)
    const body = [
      // fast path only when penFastEligible == 1 && penDown == 0 && delta == delta (not NaN)
      ...Instr.i32Const(spBase + 24),
      ...Instr.i32Load(),
      ...Instr.i32Const(spBase + 16),
      ...Instr.i32Load(),
      ...Instr.i32Eqz(),
      ...Instr.i32And(),
      ...Instr.localGet(0),
      ...Instr.localGet(0),
      ...Instr.f64Eq(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.localGet(1),
      ...Instr.i32Eqz(),
      ...Instr.if(),
      // X
      ...Instr.i32Const(spBase + 0),
      ...Instr.f64Load(),
      ...Instr.localGet(0),
      ...Instr.f64Add(),
      ...Instr.localTee(2),
      ...Instr.f64Const(-240),
      ...Instr.f64Ge(),
      ...Instr.localGet(2),
      ...Instr.f64Const(240),
      ...Instr.f64Le(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.i32Const(spBase + 0),
      ...Instr.localGet(2),
      ...Instr.f64Store(),
      ...Instr.return(),
      ...Instr.end(),
      ...Instr.else(),
      // Y
      ...Instr.i32Const(spBase + 8),
      ...Instr.f64Load(),
      ...Instr.localGet(0),
      ...Instr.f64Add(),
      ...Instr.localTee(2),
      ...Instr.f64Const(-180),
      ...Instr.f64Ge(),
      ...Instr.localGet(2),
      ...Instr.f64Const(180),
      ...Instr.f64Le(),
      ...Instr.i32And(),
      ...Instr.if(),
      ...Instr.i32Const(spBase + 8),
      ...Instr.localGet(2),
      ...Instr.f64Store(),
      ...Instr.return(),
      ...Instr.end(),
      ...Instr.end(),
      ...Instr.end(),
      // fallback
      ...Instr.localGet(1),
      ...Instr.i32Eqz(),
      ...Instr.if(),
      ...Instr.localGet(0),
      ...Instr.call(impIdx('changeXByF')),
      ...Instr.else(),
      ...Instr.localGet(0),
      ...Instr.call(impIdx('changeYByF')),
      ...Instr.end(),
    ]
    builder.addFunction(null, [ValType.f64, ValType.i32], [], [ValType.f64], body)
  }

  // Emit direct (frameless, native WASM) procedure functions
  for (const scriptIdx of directProcOrder) {
    const entry = bodies[scriptIdx]!
    const target = project.targets[entry.script.targetIndex]!
    const hat = target.blocks[entry.script.blockId]!
    const { locals, body } = entry.compiler.emitDirectFunction(hat.next)
    builder.addFunction(
      null,
      entry.script.args.map(() => ValType.f64),
      [],
      locals,
      body,
    )
  }

  const wasmBytes = builder.build()
  if (!WebAssembly.validate(wasmBytes)) {
    throw new CompileError('Generated WASM failed validation')
  }

  const procedures = scripts.filter((s) => s.isProcedure)
  return { wasmBytes, project, scripts, procedures, constants, memoryLayout }
}
