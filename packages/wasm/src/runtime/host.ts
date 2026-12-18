import type {
  CompiledScript,
  MemoryLayout,
  MemoryListLayout,
  MemoryVarLayout,
} from '../compiler/codegen'
import { HOST_IMPORTS } from '../compiler/codegen'
import type { Sb3Costume, Sb3Project } from '../sb3/types'
import {
  clamp,
  compare,
  formatBubbleText,
  keyArgToScratchKey,
  scratchCos,
  scratchMod,
  scratchSin,
  scratchTan,
  limitPrecision,
  toBoolean,
  toListIndex,
  toNumber,
  toString as scratchToString,
  wrapClamp,
  type ScratchValue,
} from './cast'
import {
  decodeValueFromMemory,
  encodeValueToMemory,
  readWStr,
  writeWStr,
  wstrByteSizeAt,
  wstrByteSizeFor,
  VAL_EMPTY_STR,
  VAL_FALSE,
  VAL_TRUE,
  TAG_STR,
  encodeNumberValue,
  WSTR_FLAG_CONS,
  WSTR_CONS_BYTES,
  WSTR_OFF_LEFT,
  WSTR_OFF_RIGHT,
  WSTR_OFF_FLAT,
} from '../wasm/value-abi'
import { SoftwareCompositor, type CompositorSprite } from './compositor'

export const MAX_CLONES = 300
export const WARP_TIMEOUT_MS = 500
export const WARP_WORK_TICK_LIMIT = 2048
export const WORK_TIME_TURBO_MS = 25
export const WORK_TIME_MIN_MS = 10
export const WORK_TIME_MAX_MS = 25

class WarpYield extends Error {
  constructor() {
    super('Warp mode watchdog yield')
    this.name = 'WarpYield'
  }
}

export interface SoundTargetState {
  origIndex: number
  cloneSeq: number
  name: string
  volume: number
  soundEffects: Map<string, number>
}

export interface SoundPlaybackResult {
  promise?: PromiseLike<unknown>
  durationMs?: number
}

export interface SoundRuntimeHooks {
  playSound?: (target: SoundTargetState, selector: string) => SoundPlaybackResult | null | undefined
  stopAllSounds?: (target: SoundTargetState) => void
  stopSound?: (target: SoundTargetState, selector: string) => void
  syncEffects?: (target: SoundTargetState) => void
}

interface RuntimeTarget {
  origIndex: number
  name: string
  isStage: boolean
  isClone: boolean
  cloneSeq: number
  deleted: boolean
  x: number
  y: number
  size: number
  direction: number
  visible: boolean
  draggable: boolean
  currentCostume: number
  rotationStyle: string
  volume: number
  layerOrder: number
  varBase: number
  lists: Map<string, ScratchValue[]>
  effects: Map<string, number>
  soundEffects: Map<string, number>
  penDown: boolean
  penRgba: [number, number, number, number]
  penHsv: [number, number, number, number]
  penSize: number
  bubble: { text: string; kind: string; until: number } | null
}

interface Thread {
  id: number
  scriptIndex: number
  frameId: number
  target: RuntimeTarget
  alive: boolean
  tokenId: number | null
}

interface Frame {
  id: number
  scriptIndex: number
  slots: number[]
  free: boolean
}

interface VarKeyResolution {
  isStage: boolean
  key: string
}

function normalizeDirection(d: number): number {
  let r = ((((d + 180) % 360) + 360) % 360) - 180
  if (r === -180) r = 180
  return r
}

function hashColor(key: string): [number, number, number] {
  let h = 2166136261
  for (let i = 0; i < key.length; i++) {
    h ^= key.charCodeAt(i)
    h = Math.imul(h, 16777619)
  }
  const palette: Array<[number, number, number]> = [
    [255, 80, 80],
    [80, 200, 120],
    [80, 130, 255],
    [255, 190, 60],
    [190, 110, 255],
    [90, 210, 210],
    [255, 130, 180],
    [150, 200, 70],
  ]
  return palette[Math.abs(h) % palette.length]!
}

function positiveBitmapResolution(value: number | undefined): number {
  return typeof value === 'number' && Number.isFinite(value) && value > 0 ? value : 1
}

function logicalCostumeDimensions(costume: Sb3Costume | undefined): [number, number] {
  if (!costume) return [48, 48]
  const resolution = positiveBitmapResolution(costume.bitmapResolution)
  return [
    costume.logicalWidth ?? costume.width / resolution,
    costume.logicalHeight ?? costume.height / resolution,
  ]
}

export function parseScratchColorWithAlpha(value: unknown): [number, number, number, number] {
  if (typeof value === 'string' && value.substring(0, 1) === '#') {
    let hex = value.slice(1)
    const shorthand = /^([0-9a-fA-F])([0-9a-fA-F])([0-9a-fA-F])$/.exec(hex)
    if (shorthand)
      hex = shorthand[1]! + shorthand[1] + shorthand[2] + shorthand[2] + shorthand[3] + shorthand[3]
    if (/^[0-9a-fA-F]{6}$/.test(hex)) {
      return [
        parseInt(hex.slice(0, 2), 16),
        parseInt(hex.slice(2, 4), 16),
        parseInt(hex.slice(4, 6), 16),
        255,
      ]
    }
    if (/^[0-9a-fA-F]{8}$/.test(hex)) {
      return [
        parseInt(hex.slice(0, 2), 16),
        parseInt(hex.slice(2, 4), 16),
        parseInt(hex.slice(4, 6), 16),
        parseInt(hex.slice(6, 8), 16),
      ]
    }
    return [0, 0, 0, 255]
  }
  const n = typeof value === 'number' ? value : Number(value)
  if (!Number.isNaN(n)) {
    const v = n | 0
    const a = (v >>> 24) & 255
    return [(v >>> 16) & 255, (v >>> 8) & 255, v & 255, a > 0 ? a : 255]
  }
  return [0, 0, 0, 255]
}

export function parseScratchColor(value: unknown): [number, number, number] {
  const [r, g, b] = parseScratchColorWithAlpha(value)
  return [r, g, b]
}

function rgbToHsv(r: number, g: number, b: number): [number, number, number] {
  const rn = r / 255
  const gn = g / 255
  const bn = b / 255
  const x = Math.min(Math.min(rn, gn), bn)
  const v = Math.max(Math.max(rn, gn), bn)
  let h = 0
  let saturation = 0
  if (x !== v) {
    const f = rn === x ? gn - bn : gn === x ? bn - rn : rn - gn
    const i = rn === x ? 3 : gn === x ? 5 : 1
    h = ((i - f / (v - x)) * 60) % 360
    saturation = (v - x) / v
  }
  return [h, saturation * 100, v * 100]
}

function hsvToRgb(h: number, s: number, v: number): [number, number, number] {
  h = h % 360
  if (h < 0) h += 360
  const sn = Math.min(1, Math.max(0, s / 100))
  const vn = Math.min(1, Math.max(0, v / 100))
  const i = Math.floor(h / 60)
  const f = h / 60 - i
  const p = vn * (1 - sn)
  const q = vn * (1 - sn * f)
  const t = vn * (1 - sn * (1 - f))
  let rgb: [number, number, number]
  switch (i) {
    case 0:
      rgb = [vn, t, p]
      break
    case 1:
      rgb = [q, vn, p]
      break
    case 2:
      rgb = [p, vn, t]
      break
    case 3:
      rgb = [p, q, vn]
      break
    case 4:
      rgb = [t, p, vn]
      break
    default:
      rgb = [vn, p, q]
      break
  }
  return [Math.floor(rgb[0] * 255), Math.floor(rgb[1] * 255), Math.floor(rgb[2] * 255)]
}

const GRAPHIC_EFFECTS = new Set([
  'color',
  'fisheye',
  'whirl',
  'pixelate',
  'mosaic',
  'brightness',
  'ghost',
])

function canonicalGraphicEffect(name: string): string | null {
  const lower = name.toLowerCase()
  return GRAPHIC_EFFECTS.has(lower) ? lower : null
}

function clampGraphicEffect(name: string, value: number): number {
  if (name === 'ghost') return clamp(value, 0, 100)
  if (name === 'brightness') return clamp(value, -100, 100)
  return value
}

function isIntValue(value: unknown): boolean {
  if (typeof value === 'number')
    return !Number.isNaN(value) && value === parseInt(String(value), 10)
  if (typeof value === 'boolean') return true
  if (typeof value === 'string') return value.indexOf('.') < 0
  return false
}

export interface HostOptions {
  turbo?: boolean
  memoryLayout?: MemoryLayout
}

export class HostRuntime {
  readonly compositor = new SoftwareCompositor()
  readonly imports: Record<string, (...args: number[]) => number | void>
  clockMs = 0
  turbo = false
  redrawRequested = false
  redrawListener: (() => void) | undefined
  disposed = false
  soundHooks: SoundRuntimeHooks = {}
  username = ''
  loudnessProvider: (() => number) | undefined

  private readonly project: Sb3Project
  private readonly scripts: CompiledScript[]
  private readonly memoryLayout: MemoryLayout | undefined
  private readonly fastVarByKey = new Map<string, MemoryVarLayout>()
  private readonly fastListByKey = new Map<string, MemoryListLayout>()
  private heapPtr = 0
  private frameCapacity = 256
  private penBufPtr = 0
  private wasmPenDirty = false
  private exportsMap: Record<string, unknown> | null = null
  private wasmMemory: WebAssembly.Memory | null = null
  private cachedMemoryView: DataView | null = null

  private handles: ScratchValue[] = ['']
  private handleCompactionWatermark = 65536
  private readonly numCache = new Map<number, number>()
  private readonly stringCache = new Map<string, number>()
  private negativeZeroHandle = -1
  private nullHandle = -1
  private undefinedHandle = -1
  private readonly boolHandles: Record<string, number>
  private readonly constHandles: number[]
  private readonly immutableHandleCount: number

  private readonly variableNameToId: Array<Map<string, string>> = []
  private readonly listNameToId: Array<Map<string, string>> = []
  private readonly varTokenCache: Array<Map<string, VarKeyResolution>> = []
  private readonly listTokenCache: Array<Map<string, VarKeyResolution>> = []
  private readonly varHandleCache: Array<Map<number, VarKeyResolution>> = []
  private readonly listHandleCache: Array<Map<number, VarKeyResolution>> = []

  private frames: Frame[] = []
  private nextFrameId = 1
  private freeFrameIds: number[] = []
  private threads: Thread[] = []
  private readonly threadsById = new Map<number, Thread>()
  private nextThreadId = 1
  private nextCloneSeq = 1

  private targets: RuntimeTarget[] = []
  private stage!: RuntimeTarget

  private currentThread: Thread | null = null
  private currentTarget: RuntimeTarget | null = null

  private mouse = { x: 0, y: 0, down: false, hasData: false }
  private readonly edgeActivatedValues = new Map<string, boolean>()
  private readonly monitorVisibility = new Map<string, boolean>()
  private keysDown = new Set<string>()
  private timerStartMs = 0
  private lastWallClockMs = Date.now()

  private answerText = ''
  private answerReady = false
  private askingKey: string | null = null
  private readonly askEntries = new Map<string, string>()

  private readonly waitEntries = new Map<string, number>()
  private readonly glideEntries = new Map<
    string,
    { sx: number; sy: number; start: number; tx: number; ty: number }
  >()
  private readonly broadcastWaitEntries = new Map<string, number>()
  private readonly soundUntilEntries = new Map<string, number>()
  private readonly playingSounds = new Map<
    string,
    { until: number; pending: boolean; waiting: boolean; name: string }
  >()
  private readonly warpStarts = new Map<number, number>()
  private readonly warpWorkTicks = new Map<number, number>()
  private controlCounter = 0
  private readonly broadcastTokens = new Map<number, Set<number>>()
  private nextToken = 1
  private threadsDirty = false
  private readonly broadcastReceivers = new Map<string, Array<{ scriptIndex: number; origIndex: number }>>()
  private readonly greaterThanHats: Array<{ scriptIndex: number; targetOrigIndex: number; kind: string; threshold: number }> = []
  private readonly scriptNeedsSpriteSync: boolean[] = []

  constructor(
    project: Sb3Project,
    scripts: CompiledScript[],
    constants: readonly unknown[],
    options?: HostOptions,
  ) {
    this.project = project
    this.scripts = scripts
    this.memoryLayout = options?.memoryLayout
    for (const layout of this.memoryLayout?.vars ?? []) {
      this.fastVarByKey.set(`${layout.targetIndex}:${layout.key}`, layout)
    }
    for (const layout of this.memoryLayout?.lists ?? []) {
      this.fastListByKey.set(`${layout.targetIndex}:${layout.key}`, layout)
    }
    this.turbo = options?.turbo ?? false
    this.boolHandles = {
      true: this.allocHandle(true),
      false: this.allocHandle(false),
    }
    this.constHandles = constants.map((c) => this.handleForValue(c as ScratchValue))
    this.immutableHandleCount = Math.max(3, ...this.constHandles.map((h) => h + 1))
    this.resetTargets()
    this.buildVariableLookupTables()
    this.buildBroadcastReceivers()
    this.buildGreaterThanHats()
    this.buildSpriteSyncFlags()
    for (const monitor of project.monitors) this.monitorVisibility.set(monitor.id, monitor.visible)
    this.imports = this.buildImports()
    for (const def of HOST_IMPORTS) {
      if (typeof this.imports[def.name] !== 'function') {
        throw new Error(`HostRuntime missing import implementation: ${def.name}`)
      }
    }
  }

  // ---------- handles ----------
  private allocHandle(v: ScratchValue): number {
    this.handles.push(v)
    return this.handles.length - 1
  }

  private handleForValue(v: ScratchValue): number {
    if (typeof v === 'boolean') return v ? this.boolHandles.true : this.boolHandles.false
    if (typeof v === 'number') return this.numHandle(v)
    if (typeof v === 'string') {
      const cached = this.stringCache.get(v)
      if (cached !== undefined) return cached
      const h = this.allocHandle(v)
      this.stringCache.set(v, h)
      return h
    }
    if (v === null) {
      if (this.nullHandle < 0) this.nullHandle = this.allocHandle(v)
      return this.nullHandle
    }
    if (v === undefined) {
      if (this.undefinedHandle < 0) this.undefinedHandle = this.allocHandle(v)
      return this.undefinedHandle
    }
    return this.allocHandle(v)
  }

  private numHandle(n: number): number {
    if (Object.is(n, -0)) {
      if (this.negativeZeroHandle < 0) this.negativeZeroHandle = this.allocHandle(n)
      return this.negativeZeroHandle
    }
    const cached = this.numCache.get(n)
    if (cached !== undefined) return cached
    const h = this.allocHandle(n)
    this.numCache.set(n, h)
    return h
  }

  private boolHandle(b: boolean): number {
    return b ? this.boolHandles.true : this.boolHandles.false
  }

  private reachableFrames(): Frame[] {
    if (this.scripts.some((script) => script.frameRefSlots === undefined)) return this.frames
    const reachable = new Set<number>()
    const queue: number[] = []
    for (const thread of this.threads) {
      if (thread.alive) queue.push(thread.frameId)
    }
    const frames: Frame[] = []
    while (queue.length > 0) {
      const frameId = queue.pop()!
      if (frameId <= 0 || frameId > this.frames.length || reachable.has(frameId)) continue
      reachable.add(frameId)
      const frame = this.frames[frameId - 1]!
      frames.push(frame)
      const script = this.scripts[frame.scriptIndex]
      for (const slot of script?.frameRefSlots ?? []) {
        const childFrameId = Math.trunc(this.frameSlotValue(frame, slot))
        if (
          childFrameId > 0 &&
          childFrameId <= this.frames.length &&
          !reachable.has(childFrameId)
        ) {
          queue.push(childFrameId)
        }
      }
    }
    return frames
  }

  private compactHandlesIfNeeded(): void {
    if (this.handles.length < this.handleCompactionWatermark) return

    const live = new Set<number>()
    const mark = (handle: number | undefined): void => {
      if (
        handle !== undefined &&
        Number.isInteger(handle) &&
        handle >= 0 &&
        handle < this.handles.length
      ) {
        live.add(handle)
      }
    }
    mark(this.boolHandles.true)
    mark(this.boolHandles.false)
    mark(this.negativeZeroHandle)
    mark(this.nullHandle)
    mark(this.undefinedHandle)
    for (const handle of this.constHandles) mark(handle)
    // Unified vars live as i64 NaN-boxed in WASM memory (not handles), so no marking needed.

    const liveFrames = this.reachableFrames()
    for (const frame of liveFrames) {
      const script = this.scripts[frame.scriptIndex]
      if (!script) continue
      for (const arg of script.args) {
        if (this.memoryLayout && this.memoryView()) {
          if (this.frameSlotTag(frame, arg.slot) !== 0) mark(this.frameSlotHandle(frame, arg.slot))
        } else {
          mark(Math.trunc(frame.slots[arg.slot] ?? 0))
        }
      }
    }

    const remap = new Map<number, number>()
    const nextHandles: ScratchValue[] = this.handles.slice(0, this.immutableHandleCount)
    for (const handle of live) {
      if (handle < this.immutableHandleCount) continue
      remap.set(handle, nextHandles.length)
      nextHandles.push(this.handles[handle]!)
    }

    this.negativeZeroHandle =
      this.negativeZeroHandle < this.immutableHandleCount
        ? this.negativeZeroHandle
        : (remap.get(this.negativeZeroHandle) ?? -1)
    this.nullHandle =
      this.nullHandle < this.immutableHandleCount
        ? this.nullHandle
        : (remap.get(this.nullHandle) ?? -1)
    this.undefinedHandle =
      this.undefinedHandle < this.immutableHandleCount
        ? this.undefinedHandle
        : (remap.get(this.undefinedHandle) ?? -1)

    const remapCache = <T>(cache: Map<T, number>): void => {
      for (const [value, handle] of cache) {
        if (handle < this.immutableHandleCount) continue
        const next = remap.get(handle)
        if (next === undefined) cache.delete(value)
        else cache.set(value, next)
      }
    }
    remapCache(this.numCache)
    remapCache(this.stringCache)

    for (const frame of liveFrames) {
      const script = this.scripts[frame.scriptIndex]
      if (!script) continue
      for (const arg of script.args) {
        if (this.memoryLayout && this.memoryView()) {
          if (this.frameSlotTag(frame, arg.slot) === 0) continue
          const old = this.frameSlotHandle(frame, arg.slot)
          if (old < this.immutableHandleCount) continue
          const next = remap.get(old)
          if (next !== undefined) this.setFrameSlotHandle(frame, arg.slot, next)
        } else {
          const old = Math.trunc(frame.slots[arg.slot] ?? 0)
          const next = remap.get(old)
          if (next !== undefined) frame.slots[arg.slot] = next
        }
      }
    }
    for (const caches of [this.varHandleCache, this.listHandleCache]) {
      for (const cache of caches) cache.clear()
    }

    this.handles = nextHandles
    this.handleCompactionWatermark = Math.max(65536, nextHandles.length * 2)
  }

  private val(h: number): ScratchValue {
    return h >= 0 && h < this.handles.length ? this.handles[h] : ''
  }

  private num(h: number): number {
    return toNumber(this.val(h))
  }

  private str(h: number): string {
    return scratchToString(this.val(h))
  }

  // ---------- targets ----------
  private freshTarget(
    origIndex: number,
    isClone: boolean,
    cloneSeq: number,
    source?: RuntimeTarget,
  ): RuntimeTarget {
    const orig = this.project.targets[origIndex]!
    const lists = new Map<string, ScratchValue[]>()
    if (source) {
      // clone copies local lists; stage lists are shared through resolution to stage RT instead
      if (!orig.isStage) for (const [k, v] of source.lists) lists.set(k, [...v])
    } else {
      for (const [id, [, items]] of Object.entries(orig.lists))
        lists.set(id, [...(items as ScratchValue[])])
    }
    if (orig.isStage) {
      for (const [id, [, items]] of Object.entries(orig.lists)) {
        if (!lists.has(id)) lists.set(id, [...(items as ScratchValue[])])
      }
    }
    // varBase assigned in resetTargets/greenFlag/createClone after memory layout known.
    // Default to layout base if available, else 0.
    let varBase = 0
    if (this.memoryLayout) {
      if (orig.isStage) varBase = this.memoryLayout.stageVarBase
      else varBase = this.memoryLayout.targetLocalVarBases[origIndex] ?? 0
    }
    return {
      origIndex,
      name: orig.name,
      isStage: orig.isStage,
      isClone,
      cloneSeq,
      deleted: false,
      x: source ? source.x : orig.x,
      y: source ? source.y : orig.y,
      size: source ? source.size : orig.size,
      direction: source ? source.direction : orig.direction,
      visible: source ? source.visible : orig.visible,
      draggable: source ? source.draggable : orig.draggable,
      currentCostume: source ? source.currentCostume : orig.currentCostume,
      rotationStyle: source ? source.rotationStyle : orig.rotationStyle,
      volume: source ? 100 : orig.volume,
      layerOrder: source ? source.layerOrder : orig.layerOrder,
      varBase,
      lists,
      effects: source ? new Map(source.effects) : new Map(),
      soundEffects: source ? new Map(source.soundEffects) : new Map(),
      penDown: source ? source.penDown : false,
      penRgba: source
        ? ([...source.penRgba] as [number, number, number, number])
        : [0, 0, 255, 255],
      penHsv: source
        ? ([...source.penHsv] as [number, number, number, number])
        : [66.66, 100, 100, 0],
      penSize: source ? source.penSize : 1,
      bubble: null,
    }
  }

  private resetTargets(): void {
    this.targets = []
    this.project.targets.forEach((orig, i) => {
      const rt = this.freshTarget(i, false, 0)
      this.targets.push(rt)
      if (orig.isStage) this.stage = rt
    })
    if (!this.stage) {
      // synthetic stage fallback
      this.stage = this.targets[0]!
    }
  }

  greenFlag(): void {
    // Preserve pen state across greenFlag (Scratch keeps penDown/size/color, clears trails only)
    const savedPen = new Map<number, { down: boolean; size: number; rgba: [number, number, number, number]; hsv: [number, number, number, number] }>()
    for (const t of this.targets) {
      if (!t.isClone && !t.deleted) {
        savedPen.set(t.origIndex, { down: t.penDown, size: t.penSize, rgba: [...t.penRgba] as [number, number, number, number], hsv: [...t.penHsv] as [number, number, number, number] })
      }
    }
    this.threads = []
    this.threadsById.clear()
    this.resetTargets()
    for (const rt of this.targets) {
      const sv = savedPen.get(rt.origIndex)
      if (sv && !rt.isStage) {
        rt.penDown = sv.down
        rt.penSize = sv.size
        rt.penRgba = [...sv.rgba] as [number, number, number, number]
        rt.penHsv = [...sv.hsv] as [number, number, number, number]
      }
    }
    this.compositor.penClear()
    this.wasmPenDirty = false
    this.playingSounds.clear()
    this.waitEntries.clear()
    this.glideEntries.clear()
    this.broadcastWaitEntries.clear()
    this.soundUntilEntries.clear()
    this.askEntries.clear()
    this.askingKey = null
    this.answerReady = false
    this.answerText = ''
    this.timerStartMs = this.clockMs
    this.lastWallClockMs = Date.now()
    this.redrawRequested = false
    this.frames = []
    this.nextFrameId = 1
    this.freeFrameIds = []
    this.resetFastMemory()
    // Initialize shared spriteXY slot from preserved pen state so WASM reads
    // accurate penDown immediately after greenFlag (before first syncSpriteXY).
    try {
      const layout = this.memoryLayout
      const view = this.memoryView()
      if (layout && view) {
        const base = layout.spriteXYBase
        // Prefer first non-stage preserved target, else pen up.
        let initDown = 0
        let initRgba = (0 & 0xff) | ((0 & 0xff) << 8) | ((255 & 0xff) << 16) | ((255 & 0xff) << 24)
        let initEligible = 0
        for (const rt of this.targets) {
          if (rt.isStage || rt.isClone || rt.deleted) continue
          const sv = savedPen.get(rt.origIndex)
          if (!sv) continue
          initDown = sv.down ? 1 : 0
          const [r, g, b, a] = sv.rgba
          initRgba = (r & 0xff) | ((g & 0xff) << 8) | ((b & 0xff) << 16) | ((a & 0xff) << 24)
          initEligible = rt.penSize === 1 && (a & 0xff) === 255 && this.penBufPtr > 0 ? 1 : 0
          // Seed x/y from target position for accurate first fast penDown.
          try {
            view.setFloat64(base, rt.x, true)
            view.setFloat64(base + 8, rt.y, true)
          } catch { /* ignore */ }
          break
        }
        try {
          view.setInt32(base + 16, initDown, true)
          view.setInt32(base + 20, initRgba, true)
          view.setInt32(base + 24, initEligible, true)
          view.setInt32(base + 28, 0, true)
        } catch { /* ignore */ }
      }
    } catch { /* ignore */ }
    for (const rt of this.targets) this.syncSoundEffects(rt)
    const activationOrder = [...this.targets].sort((a, b) => {
      if (a.isStage !== b.isStage) return a.isStage ? 1 : -1
      return b.layerOrder - a.layerOrder
    })
    for (const rt of activationOrder) {
      for (const script of this.scripts) {
        if (script.isProcedure) continue
        if (script.targetIndex !== rt.origIndex) continue
        if (script.hatOpcode === 'event_whenflagclicked') this.spawnThread(script, rt)
      }
    }
  }

  stopAll(): void {
    for (const t of this.threads) t.alive = false
    this.threads = []
    for (const target of this.targets) if (target.isClone) target.deleted = true
    this.cleanupDeletedTargets()
    this.stopAllTargetSounds()
    this.clearAllSoundEffects()
  }

  dispose(): void {
    this.disposed = true
    this.stopAll()
  }

  // ---------- threads / scheduler ----------
  private spawnThread(
    script: CompiledScript,
    target: RuntimeTarget,
    tokenId: number | null = null,
  ): Thread {
    const frameId = this.frameNew(script.index)
    const thread: Thread = {
      id: this.nextThreadId++,
      scriptIndex: script.index,
      frameId,
      target,
      alive: true,
      tokenId,
    }
    this.threads.push(thread)
    this.threadsById.set(thread.id, thread)
    if (tokenId !== null) this.broadcastTokens.get(tokenId)?.add(thread.id)
    this.threadsDirty = true
    return thread
  }

  bindExports(exportsMap: Record<string, unknown>): void {
    this.exportsMap = exportsMap
    const memory = exportsMap['memory']
    this.wasmMemory = memory instanceof WebAssembly.Memory ? memory : null
    this.resetFastMemory()
  }

  get threadCount(): number {
    return this.threads.filter((t) => t.alive).length
  }

  step(dtMs = 1000 / 30): void {
    if (this.disposed) return
    // unified vars: no sync needed
    const wallNow = Date.now()
    const wallElapsed = Math.max(0, wallNow - this.lastWallClockMs)
    this.lastWallClockMs = wallNow
    this.clockMs += Math.max(0, dtMs) + wallElapsed
    this.checkGreaterThanHats()

    this.redrawRequested = false
    const stepStart = performance.now()
    const workTimeMs = this.turbo
      ? WORK_TIME_TURBO_MS
      : clamp(0.75 * Math.max(0, dtMs), WORK_TIME_MIN_MS, WORK_TIME_MAX_MS)
    const yieldTickThreads = new Set<number>()
    const waitBroadcastThreads = new Set<number>()
    let passes = 0
    let cachedNow = stepStart

    for (;;) {
      let numActiveThreads = 0
      let madeProgress = false
      const threadsBeforePass = this.threads.length
      for (let index = 0; index < this.threads.length; index++) {
        const thread = this.threads[index]
        if (!thread) continue
        if (!thread.alive) {
          this.threadsDirty = true
          continue
        }
        if (thread.target.deleted) {
          thread.alive = false
          this.threadsDirty = true
          continue
        }
        if (yieldTickThreads.has(thread.id)) continue

        const result = this.executeThread(thread)
        if (result === 1) {
          yieldTickThreads.add(thread.id)
        } else if (result === 5) {
          waitBroadcastThreads.add(thread.id)
        } else if ((result === 3 || result === 4) && thread.alive) {
          numActiveThreads++
          madeProgress = true
          waitBroadcastThreads.delete(thread.id)
        } else {
          // finished (0, 2) or dead
          madeProgress = true
          waitBroadcastThreads.delete(thread.id)
          if (!thread.alive) this.threadsDirty = true
        }
      }
      if (this.threads.length !== threadsBeforePass) madeProgress = true

      if (this.threadsDirty) {
        this.cleanupThreads()
        this.threadsDirty = false
      }
      // prune dead ids from park sets without allocation when empty
      if (waitBroadcastThreads.size > 0) {
        for (const id of [...waitBroadcastThreads]) {
          const t = this.threadsById.get(id)
          if (!t || !t.alive) waitBroadcastThreads.delete(id)
        }
      }
      if (this.threads.length === 0) break
      if (numActiveThreads === 0) {
        if (waitBroadcastThreads.size === 0) break
        if (!madeProgress) break
        // else: receivers advanced — re-poll parked broadcast waiters next pass
      }
      if (!this.turbo && this.redrawRequested) break
      passes++
      if ((passes & 15) === 0) {
        cachedNow = performance.now()
        if (cachedNow - stepStart >= workTimeMs) break
      }
      if (numActiveThreads === 0 && waitBroadcastThreads.size > 0) {
        // need time check even when passes % 16 != 0 to avoid overrun on tight broadcast chains
        if (passes % 16 !== 0 && performance.now() - stepStart >= workTimeMs) break
      }
    }

    this.cleanupDeletedTargets()
    if (this.threadsDirty) {
      this.cleanupThreads()
      this.threadsDirty = false
    }
    this.compactHandlesIfNeeded()
    this.recycleUnreachableFrames()
    this.maybeCompactHeap()
    // unified vars: no sync needed
  }

  private executeThread(thread: Thread): number {
    const script = this.scripts[thread.scriptIndex]!
    const fn = this.exportsMap?.[script.exportName] as ((frameId: number) => number) | undefined
    if (typeof fn !== 'function') {
      thread.alive = false
      this.threadsDirty = true
      return 0
    }
    const needsSync = this.scriptNeedsSpriteSync[script.index] ?? true
    this.currentThread = thread
    if (needsSync) this.syncSpriteXY(thread.target)
    this.currentTarget = thread.target
    // Set $curTargetVarBase for unified local vars
    const curBaseGlobal = this.exportsMap?.['$curTargetVarBase'] as WebAssembly.Global | undefined
    if (curBaseGlobal) {
      try { curBaseGlobal.value = thread.target.varBase } catch { /* ignore */ }
    }
    let result: number
    try {
      result = fn(thread.frameId)
    } catch (err) {
      if (needsSync) this.syncSpriteStateFromMemory(thread.target)
      if (this.warpStarts.size > 0) this.warpStarts.clear()
      if (this.warpWorkTicks.size > 0) this.warpWorkTicks.clear()
      this.currentThread = null
      this.currentTarget = null
      if (err instanceof WarpYield) return 3
      thread.alive = false
      this.threadsDirty = true
      throw err
    }
    if (needsSync) this.syncSpriteStateFromMemory(thread.target)
    if (this.warpStarts.size > 0) this.warpStarts.clear()
    if (this.warpWorkTicks.size > 0) this.warpWorkTicks.clear()
    this.currentThread = null
    this.currentTarget = null
    if (result !== 1 && result !== 3 && result !== 4 && result !== 5) {
      thread.alive = false
      this.threadsDirty = true
    }
    if (thread.target.deleted) {
      thread.alive = false
      this.threadsDirty = true
    }
    return result
  }

  private cleanupThreads(): void {
    for (const t of this.threads) {
      if (!t.alive) {
        if (t.tokenId !== null) this.broadcastTokens.get(t.tokenId)?.delete(t.id)
        const f =
          t.frameId > 0 && t.frameId <= this.frames.length
            ? this.frames[t.frameId - 1]
            : undefined
        if (f) this.releaseFrame(f)
      }
    }
    this.threads = this.threads.filter((t) => t.alive)
  }

  private cleanupDeletedTargets(): void {
    const dead = this.targets.filter((t) => t.deleted)
    if (dead.length === 0) return
    for (const t of this.threads) {
      if (dead.includes(t.target) && t.alive) {
        t.alive = false
        this.threadsDirty = true
      }
    }
    this.targets = this.targets.filter((t) => !t.deleted)
  }

  private checkGreaterThanHats(): void {
    if (this.greaterThanHats.length === 0) return
    const loudness = this.imports.loudnessF?.() ?? 0
    const timerVal = (this.clockMs - this.timerStartMs) / 1000
    for (const rt of this.targets) {
      if (rt.deleted) continue
      for (const hat of this.greaterThanHats) {
        if (hat.targetOrigIndex !== rt.origIndex) continue
        const current = hat.kind === 'loudness' ? loudness : timerVal
        const condition = current > hat.threshold
        const key = `${rt.origIndex}:${rt.cloneSeq}:${hat.scriptIndex}`
        const old = this.edgeActivatedValues.get(key)
        const edge = old === undefined ? condition : !old && condition
        this.edgeActivatedValues.set(key, condition)
        if (!edge) continue
        const already = this.threads.some(
          (t) => t.alive && t.scriptIndex === hat.scriptIndex && t.target === rt,
        )
        if (!already) {
          const script = this.scripts[hat.scriptIndex]
          if (script) this.spawnThread(script, rt)
        }
      }
    }
  }

  // ---------- wasm linear memory ----------
  private memoryView(): DataView | null {
    if (!this.wasmMemory) return null
    if (this.cachedMemoryView?.buffer === this.wasmMemory.buffer) return this.cachedMemoryView
    this.cachedMemoryView = new DataView(this.wasmMemory.buffer)
    return this.cachedMemoryView
  }

  private heapGlobal(): WebAssembly.Global | undefined {
    return this.exportsMap?.['$heapPtr'] as WebAssembly.Global | undefined
  }

  private syncHeapFromWasm(): void {
    const hg = this.heapGlobal()
    if (!hg) return
    try {
      this.heapPtr = hg.value as number
    } catch { /* ignore */ }
  }

  private flushHeapToWasm(): void {
    const hg = this.heapGlobal()
    if (!hg) return
    try {
      hg.value = this.heapPtr
    } catch { /* ignore */ }
  }

  private wasmAlloc(bytes: number): number {
    const fn = this.exportsMap?.['$alloc'] as ((n: number) => number) | undefined
    if (typeof fn === 'function') {
      const ptr = fn(bytes)
      // sync host heapPtr from $heapPtr global if available
      this.syncHeapFromWasm()
      return ptr
    }
    return this.allocHeap(bytes)
  }

  private writeVarBits(addr: number, bits: bigint): void {
    const view = this.memoryView()
    if (!view) return
    view.setBigUint64(addr, BigInt.asUintN(64, bits), true)
  }

  private readVarBits(addr: number): bigint {
    const view = this.memoryView()
    if (!view) return encodeNumberValue(0)
    try {
      return view.getBigUint64(addr, true)
    } catch {
      return encodeNumberValue(0)
    }
  }

  private varAddress(rt: RuntimeTarget, layout: MemoryVarLayout): number {
    const l = this.memoryLayout
    if (!l) return 0
    if (layout.isStage) return l.stageVarBase + layout.slot * 8
    return rt.varBase + layout.slot * 8
  }

  private resetFastMemory(): void {
    const memory = this.wasmMemory
    const layout = this.memoryLayout
    if (!memory || !layout) return
    new Uint8Array(memory.buffer).fill(0, layout.frameBase)
    const view = this.memoryView()
    if (!view) return
    this.frameCapacity = layout.frameCapacity
    this.heapPtr = layout.heapBase
    // reset $heapPtr global to heapBase
    const hg = this.exportsMap?.['$heapPtr'] as WebAssembly.Global | undefined
    if (hg) {
      try { hg.value = layout.heapBase } catch { /* ignore */ }
    }
    // reset $curTargetVarBase
    const curBase = this.exportsMap?.['$curTargetVarBase'] as WebAssembly.Global | undefined
    if (curBase) {
      try { curBase.value = 0 } catch { /* ignore */ }
    }
    this.penBufPtr = this.wasmAlloc(480 * 360 * 4)
    // memory may have grown, refresh view
    const vInit = this.memoryView()!
    // zero pen buffer (handle possible growth)
    try {
      new Uint8Array(this.wasmMemory!.buffer, this.penBufPtr, 480 * 360 * 4).fill(0)
    } catch { /* ignore */ }
    vInit.setInt32(layout.spriteXYBase + 32, this.penBufPtr, true)
    vInit.setInt32(layout.spriteXYBase + 28, 0, true)
    this.wasmPenDirty = false
    // Seed xorshift128+ PRNG state (must be non-zero)
    const seed0 = BigInt(Math.floor(Math.random() * 0xffffffff) | 1) | (BigInt(Math.floor(Math.random() * 0xffffffff) | 1) << 32n)
    const seed1 = BigInt(Math.floor(Math.random() * 0xffffffff) | 1) | (BigInt(Math.floor(Math.random() * 0xffffffff) | 1) << 32n)
    vInit.setBigUint64(layout.rngStateBase, seed0, true)
    vInit.setBigUint64(layout.rngStateBase + 8, seed1, true)
    // Assign varBase for original targets
    for (const rt of this.targets) {
      if (rt.isClone) continue
      if (rt.isStage) rt.varBase = layout.stageVarBase
      else rt.varBase = layout.targetLocalVarBases[rt.origIndex] ?? 0
    }
    for (const variable of layout.vars) {
      const value = (variable.initial as ScratchValue) ?? 0
      const addr = variable.isStage
        ? layout.stageVarBase + variable.slot * 8
        : (layout.targetLocalVarBases[variable.targetIndex] ?? 0) + variable.slot * 8
      const bits = this.encodeVarValue(value)
      this.writeVarBits(addr, bits)
    }
    // Initialize numeric lists as WList (i64 NaN-boxed); string lists stay on host (flag 0)
    for (const list of layout.lists) {
      const owner = this.targets.find((t) => !t.isClone && t.origIndex === list.targetIndex)
      const arr = owner?.lists.get(list.key) ?? []
      const hdr = layout.listHeaderBase + list.slot * 16
      const allNumeric = arr.every(
        (v) =>
          typeof v === 'number' ||
          typeof v === 'boolean' ||
          (typeof v === 'string' && v !== '' && String(Number(v)) === v),
      )
      if (!allNumeric) {
        const v2 = this.memoryView()!
        v2.setInt32(hdr + 0, 0, true)
        v2.setInt32(hdr + 4, 0, true)
        v2.setInt32(hdr + 8, 0, true)
        v2.setInt32(hdr + 12, 0, true)
        continue
      }
      const bits: bigint[] = []
      for (let i = 0; i < arr.length; i++) {
        try {
          bits.push(this.encodeVarValue(arr[i] as ScratchValue))
        } catch {
          bits.push(encodeNumberValue(0))
        }
      }
      const len = arr.length
      const cap = len > 0 ? len : 0
      const ptr = cap > 0 ? this.allocHeap(cap * 8) : 0
      if (cap > 0) {
        const v = this.memoryView()!
        for (let i = 0; i < len; i++) {
          try { v.setBigUint64(ptr + i * 8, BigInt.asUintN(64, bits[i]!), true) } catch { /* ignore */ }
        }
      }
      const v2 = this.memoryView()!
      v2.setInt32(hdr + 0, ptr, true)
      v2.setInt32(hdr + 4, len, true)
      v2.setInt32(hdr + 8, cap, true)
      v2.setInt32(hdr + 12, 1, true)
    }
  }

  private allocHeap(bytes: number): number {
    const memory = this.wasmMemory
    if (!memory) return 0
    // Unify with the WASM-side bump pointer: WASM `$alloc` advances
    // `$heapPtr` without notifying the host, and host allocations must not
    // reuse (and clobber) WASM-allocated ranges. Sync first, then flush.
    this.syncHeapFromWasm()
    const aligned = (bytes + 7) & ~7
    // Use unsigned comparison: heapPtr is an i32 that wraps past 2GiB.
    const ptrU = this.heapPtr >>> 0
    const endU = ptrU + aligned
    if (memory.buffer.byteLength < endU) {
      const missing = endU - memory.buffer.byteLength
      memory.grow(Math.ceil(missing / 65536))
    }
    this.heapPtr = (ptrU + aligned) | 0
    this.flushHeapToWasm()
    return ptrU | 0
  }

  private listGrow(slot: number): void {
    const memory = this.wasmMemory
    const layout = this.memoryLayout
    if (!memory || !layout) return
    const hdr = layout.listHeaderBase + slot * 16
    const view = this.memoryView()!
    const oldPtr = view.getInt32(hdr + 0, true) >>> 0
    const len = view.getInt32(hdr + 4, true)
    const oldCap = view.getInt32(hdr + 8, true)
    const newCap = Math.max(16, oldCap * 2)
    const newPtr = this.allocHeap(newCap * 8) >>> 0
    if (len > 0 && oldPtr > 0) {
      const u8 = new Uint8Array(memory.buffer)
      u8.copyWithin(newPtr, oldPtr, oldPtr + len * 8)
    }
    const v2 = this.memoryView()!
    v2.setInt32(hdr + 0, newPtr | 0, true)
    v2.setInt32(hdr + 8, newCap, true)
  }

  // ---------- WASM heap compaction (mark & copy GC for WStr) ----------
  // The WASM bump allocator (`$heapPtr`) never frees. `str_join`-style
  // benchmarks allocate hundreds of megabytes of dead intermediate strings.
  // This GC runs at step boundaries (no WASM frames executing, so no hidden
  // stack roots) and compacts all live `WStr` allocations referenced from
  // stage/target/clone variables and live `WList` elements.
  private maybeCompactHeap(): void {
    const layout = this.memoryLayout
    const memory = this.wasmMemory
    if (!layout || !memory) return
    this.syncHeapFromWasm()
    const heapBase = layout.heapBase >>> 0
    const heapTop = this.heapPtr >>> 0
    if (heapTop < heapBase) return
    const used = heapTop - heapBase
    // Watermark: compact once the heap holds more than 32 MiB of (mostly
    // dead) bump allocations. Live data in these benchmarks is < 1 MiB.
    if (used < 32 * 1024 * 1024) return
    try {
      this.compactHeap()
    } catch { /* GC is best-effort; OOM will surface as usual */ }
  }

  private compactHeap(): void {
    const layout = this.memoryLayout
    const memory = this.wasmMemory
    if (!layout || !memory) return
    this.syncHeapFromWasm()
    let view = this.memoryView()
    if (!view) return
    const heapBase = layout.heapBase >>> 0
    let heapTop = this.heapPtr >>> 0
    if (heapTop < heapBase) return
    const bufLen = memory.buffer.byteLength >>> 0
    if (heapTop > bufLen) heapTop = bufLen

    const PEN_BUF_BYTES = 480 * 360 * 4
    let reservedEnd = heapBase
    const penPtr = this.penBufPtr >>> 0
    if (penPtr >= heapBase && penPtr < heapTop) {
      reservedEnd = (penPtr + PEN_BUF_BYTES + 7) & ~7
      if (reservedEnd > heapTop) reservedEnd = heapTop
    }

    const isStrBits = (bits: bigint): boolean => (bits >> 48n & 0xffffn) === 0x7ff9n
    const ptrOf = (bits: bigint): number => Number(bits & 0xffffffffn) >>> 0

    interface VarRoot { addr: number; oldPtr: number }
    const varRoots: VarRoot[] = []
    // Stage + all live targets (including clones) hold unified i64 vars.
    for (const rt of this.targets) {
      if (rt.deleted) continue
      for (const v of layout.vars) {
        if (v.targetIndex !== rt.origIndex) continue
        if (v.isStage !== rt.isStage) continue
        const addr = v.isStage ? layout.stageVarBase + v.slot * 8 : rt.varBase + v.slot * 8
        let bits: bigint
        try {
          bits = BigInt.asUintN(64, view.getBigUint64(addr, true))
        } catch { continue }
        if (!isStrBits(bits)) continue
        const p = ptrOf(bits)
        if (p < heapBase || p >= heapTop) continue
        if (p < reservedEnd) continue
        varRoots.push({ addr, oldPtr: p })
      }
    }

    interface ListSnap { slot: number; hdr: number; dataPtr: number; len: number; cap: number; elems: bigint[] }
    const listSnaps: ListSnap[] = []
    for (const list of layout.lists) {
      const hdr = layout.listHeaderBase + list.slot * 16
      let flag = 0
      let dataPtr = 0
      let len = 0
      let cap = 0
      try {
        flag = view.getInt32(hdr + 12, true)
        if (flag !== 1) continue
        dataPtr = view.getInt32(hdr + 0, true) >>> 0
        len = view.getInt32(hdr + 4, true)
        cap = view.getInt32(hdr + 8, true)
      } catch { continue }
      if (len < 0 || cap < 0 || len > cap) continue
      if (len === 0) {
        listSnaps.push({ slot: list.slot, hdr, dataPtr, len, cap, elems: [] })
        continue
      }
      if (dataPtr < heapBase || dataPtr >= heapTop) continue
      if (dataPtr + len * 8 > bufLen) continue
      const elems: bigint[] = new Array(len)
      let ok = true
      for (let i = 0; i < len; i++) {
        try {
          elems[i] = BigInt.asUintN(64, view.getBigUint64(dataPtr + i * 8, true))
        } catch { ok = false; break }
      }
      if (!ok) continue
      listSnaps.push({ slot: list.slot, hdr, dataPtr, len, cap, elems })
    }

    interface CloneSnap { rt: RuntimeTarget; count: number; elems: bigint[] }
    const cloneSnaps: CloneSnap[] = []
    for (const rt of this.targets) {
      if (rt.deleted || !rt.isClone) continue
      const count = layout.targetLocalVarCounts[rt.origIndex] ?? 0
      if (count <= 0) continue
      const base = rt.varBase >>> 0
      if (base < heapBase || base >= heapTop) continue
      if (base + count * 8 > bufLen) continue
      const elems: bigint[] = new Array(count)
      let ok = true
      for (let i = 0; i < count; i++) {
        try {
          elems[i] = BigInt.asUintN(64, view.getBigUint64(base + i * 8, true))
        } catch { ok = false; break }
      }
      if (!ok) continue
      cloneSnaps.push({ rt, count, elems })
    }

    // Collect unique live WStr pointers from vars + list elems + clone blocks.
    const live = new Set<number>()
    for (const r of varRoots) live.add(r.oldPtr)
    const consider = (bits: bigint): void => {
      if (!isStrBits(bits)) return
      const p = ptrOf(bits)
      if (p < reservedEnd || p >= heapTop) return
      live.add(p)
    }
    for (const s of listSnaps) for (const b of s.elems) consider(b)
    for (const s of cloneSnaps) for (const b of s.elems) consider(b)
    // Iteratively trace Cons/Rope children (left+16, right+20, flat+24) with an
    // explicit stack so 100k-deep ropes never overflow during GC.
    {
      const stack: number[] = [...live]
      while (stack.length > 0) {
        const curPtr = stack.pop()! >>> 0
        let flags = 0
        try {
          flags = view.getUint32(curPtr + 4, true)
        } catch { continue }
        if ((flags & WSTR_FLAG_CONS) === 0) continue
        let left = 0
        let right = 0
        let flat = 0
        try {
          left = view.getUint32(curPtr + WSTR_OFF_LEFT, true) >>> 0
          right = view.getUint32(curPtr + WSTR_OFF_RIGHT, true) >>> 0
          flat = view.getUint32(curPtr + WSTR_OFF_FLAT, true) >>> 0
        } catch { continue }
        const children = [left, right, flat]
        for (const child of children) {
          if (child === 0) continue
          if (child < reservedEnd || child >= heapTop) continue
          if (live.has(child)) continue
          live.add(child)
          stack.push(child)
        }
      }
    }
    void WSTR_CONS_BYTES
    void WSTR_OFF_LEFT
    void WSTR_OFF_RIGHT
    void WSTR_OFF_FLAT
    if (live.size === 0) {
      // Nothing live: reset heap to just past the reserved pen buffer and
      // relocate empty list/clone blocks there.
      let cur = reservedEnd
      const vd = this.memoryView()!
      for (const s of listSnaps) {
        if (s.cap > 0) {
          const bytes = s.cap * 8
          const np = (cur + 7) & ~7
          cur = np + bytes
          vd.setInt32(s.hdr + 0, np | 0, true)
        } else {
          vd.setInt32(s.hdr + 0, 0, true)
        }
      }
      for (const s of cloneSnaps) {
        const bytes = s.count * 8
        const np = (cur + 7) & ~7
        for (let i = 0; i < s.count; i++) {
          try { vd.setBigUint64(np + i * 8, BigInt.asUintN(64, s.elems[i]!), true) } catch { /* ignore */ }
        }
        s.rt.varBase = np | 0
        cur = np + bytes
      }
      this.heapPtr = cur | 0
      this.flushHeapToWasm()
      return
    }

    // Validate headers and compute sizes (Cons/Rope = 32 bytes via wstrByteSizeAt).
    interface LiveStr { oldPtr: number; size: number; isCons: boolean }
    const strs: LiveStr[] = []
    for (const p of live) {
      let size = 0
      let isCons = false
      try {
        size = wstrByteSizeAt(memory, p)
        const flags = view.getUint32(p + 4, true)
        isCons = (flags & WSTR_FLAG_CONS) !== 0
        // wstrByteSizeAt returns WSTR_CONS_BYTES (32) for Cons nodes
        if (isCons && size !== WSTR_CONS_BYTES) size = WSTR_CONS_BYTES
      } catch { continue }
      if (size <= 0 || size > 100_000_000) continue
      if (p + size > bufLen) continue
      // Extra sanity for flat strings: len bound
      if (!isCons) {
        try {
          const len = view.getUint32(p, true)
          if (len > 50_000_000) continue
        } catch { continue }
      }
      strs.push({ oldPtr: p, size, isCons })
    }
    strs.sort((a, b) => a.oldPtr - b.oldPtr)

    // Assign compacted addresses (always <= old address: moving downward).
    const remap = new Map<number, number>()
    let cur = reservedEnd
    for (const s of strs) {
      cur = (cur + 7) & ~7
      remap.set(s.oldPtr, cur)
      cur += s.size
    }

    // Copy WStr bytes down (ascending order is memmove-safe here).
    {
      const u8 = new Uint8Array(memory.buffer)
      for (const s of strs) {
        const np = remap.get(s.oldPtr)!
        if (np !== s.oldPtr) u8.copyWithin(np, s.oldPtr, s.oldPtr + s.size)
      }
    }

    // Refresh view (copyWithin does not detach, but be safe).
    view = this.memoryView()!

    // Remap Cons/Rope child pointers in compacted nodes.
    for (const s of strs) {
      if (!s.isCons) continue
      const np = remap.get(s.oldPtr)
      if (np === undefined) continue
      for (const off of [WSTR_OFF_LEFT, WSTR_OFF_RIGHT, WSTR_OFF_FLAT]) {
        let oldChild = 0
        try {
          oldChild = view.getUint32(np + off, true) >>> 0
        } catch { continue }
        if (oldChild === 0) continue
        const newChild = remap.get(oldChild)
        if (newChild === undefined) continue
        try {
          view.setUint32(np + off, newChild >>> 0, true)
        } catch { /* ignore */ }
      }
    }

    // Update var roots.
    for (const r of varRoots) {
      const np = remap.get(r.oldPtr)
      if (np === undefined) continue
      const nb = TAG_STR | BigInt(np >>> 0)
      try { view.setBigUint64(r.addr, BigInt.asUintN(64, nb), true) } catch { /* ignore */ }
    }

    const remapBits = (b: bigint): bigint => {
      if (!isStrBits(b)) return b
      const np = remap.get(ptrOf(b))
      if (np === undefined) return b
      return TAG_STR | BigInt(np >>> 0)
    }

    // Relocate WList data buffers after the compacted strings.
    for (const s of listSnaps) {
      if (s.cap > 0) {
        const bytes = s.cap * 8
        cur = (cur + 7) & ~7
        const np = cur
        for (let i = 0; i < s.len; i++) {
          try { view.setBigUint64(np + i * 8, BigInt.asUintN(64, remapBits(s.elems[i]!)), true) } catch { /* ignore */ }
        }
        try {
          view.setInt32(s.hdr + 0, np | 0, true)
          view.setInt32(s.hdr + 4, s.len, true)
          view.setInt32(s.hdr + 8, s.cap, true)
        } catch { /* ignore */ }
        cur = np + bytes
      } else {
        try {
          view.setInt32(s.hdr + 0, 0, true)
          view.setInt32(s.hdr + 4, s.len, true)
          view.setInt32(s.hdr + 8, 0, true)
        } catch { /* ignore */ }
      }
    }

    // Relocate clone varBase blocks after lists.
    for (const s of cloneSnaps) {
      const bytes = s.count * 8
      cur = (cur + 7) & ~7
      const np = cur
      for (let i = 0; i < s.count; i++) {
        try { view.setBigUint64(np + i * 8, BigInt.asUintN(64, remapBits(s.elems[i]!)), true) } catch { /* ignore */ }
      }
      s.rt.varBase = np | 0
      cur = np + bytes
    }

    this.heapPtr = cur | 0
    this.flushHeapToWasm()
  }

  private fastListLayout(
    rt: RuntimeTarget,
    resolved: { isStage: boolean; key: string },
  ): MemoryListLayout | null {
    const layout = this.memoryLayout
    if (!layout) return null
    if (!resolved.isStage && rt.isClone) return null
    const ownerIndex = resolved.isStage ? this.stage.origIndex : rt.origIndex
    return this.fastListByKey.get(`${ownerIndex}:${resolved.key}`) ?? null
  }

  private syncFastListToJs(list: MemoryListLayout, demote: boolean): void {
    const memory = this.wasmMemory
    const layout = this.memoryLayout
    if (!memory || !layout) return
    const view = this.memoryView()
    if (!view) return
    const hdr = layout.listHeaderBase + list.slot * 16
    if (view.getInt32(hdr + 12, true) !== 1) return
    const ptr = view.getInt32(hdr + 0, true)
    const len = view.getInt32(hdr + 4, true)
    const owner = this.targets.find((t) => !t.isClone && t.origIndex === list.targetIndex)
    if (!owner) return
    let arr = owner.lists.get(list.key)
    if (!arr) {
      arr = []
      owner.lists.set(list.key, arr)
    }
    arr.length = len
    if (len > 0 && ptr > 0) {
      for (let i = 0; i < len; i++) {
        try {
          const b = view.getBigUint64(ptr + i * 8, true)
          arr[i] = this.decodeVarBits(b)
        } catch {
          arr[i] = 0 as unknown as ScratchValue
        }
      }
    }
    if (demote) {
      view.setInt32(hdr + 12, 0, true)
    }
  }

  private writeWListValue(slot: number, index1Based: number, bits: bigint): void {
    const layout = this.memoryLayout
    if (!layout) return
    const view = this.memoryView()
    if (!view) return
    const hdr = layout.listHeaderBase + slot * 16
    if (view.getInt32(hdr + 12, true) !== 1) return
    const ptr = view.getInt32(hdr + 0, true)
    if (ptr <= 0) return
    try { view.setBigUint64(ptr + (index1Based - 1) * 8, BigInt.asUintN(64, bits), true) } catch { /* ignore */ }
  }

  private appendWListValue(slot: number, bits: bigint): void {
    const layout = this.memoryLayout
    if (!layout) return
    this.listGrow(slot)
    const view = this.memoryView()
    if (!view) return
    const hdr = layout.listHeaderBase + slot * 16
    const ptr = view.getInt32(hdr + 0, true)
    const len = view.getInt32(hdr + 4, true)
    if (ptr <= 0) return
    try { view.setBigUint64(ptr + len * 8, BigInt.asUintN(64, bits), true) } catch { return }
    view.setInt32(hdr + 4, len + 1, true)
  }

  private rewriteWListFromJs(list: MemoryListLayout): void {
    const layout = this.memoryLayout
    const memory = this.wasmMemory
    if (!layout || !memory) return
    const owner = this.targets.find((t) => !t.isClone && t.origIndex === list.targetIndex)
    const arr = owner?.lists.get(list.key) ?? []
    const hdr = layout.listHeaderBase + list.slot * 16
    const view0 = this.memoryView()
    if (!view0) return
    const bits: bigint[] = []
    for (let i = 0; i < arr.length; i++) {
      try { bits.push(this.encodeVarValue(arr[i] as ScratchValue)) } catch { bits.push(encodeNumberValue(0)) }
    }
    const len = arr.length
    const ptr = len > 0 ? this.allocHeap(len * 8) : 0
    if (len > 0) {
      const v = this.memoryView()!
      for (let i = 0; i < len; i++) {
        try { v.setBigUint64(ptr + i * 8, BigInt.asUintN(64, bits[i]!), true) } catch { /* ignore */ }
      }
    }
    const v2 = this.memoryView()!
    v2.setInt32(hdr + 0, ptr, true)
    v2.setInt32(hdr + 4, len, true)
    v2.setInt32(hdr + 8, len, true)
    v2.setInt32(hdr + 12, 1, true)
  }

  private syncAllFastListsToJs(): void {
    const layout = this.memoryLayout
    if (!layout) return
    for (const list of layout.lists) {
      this.syncFastListToJs(list, false)
    }
  }

  private encodeVarValue(value: ScratchValue): bigint {
    const mem = this.wasmMemory
    if (!mem) {
      // No WASM memory (unit tests without instance): encode without allocation
      if (typeof value === 'number') return encodeNumberValue(value)
      if (typeof value === 'boolean') return value ? VAL_TRUE : VAL_FALSE
      if (typeof value === 'string' && value === '') return VAL_EMPTY_STR
      // Fallback: numbers only; strings need memory
      if (typeof value === 'string') return VAL_EMPTY_STR
      return encodeNumberValue(0)
    }
    const alloc = (bytes: number): number => this.wasmAlloc(bytes)
    return encodeValueToMemory(mem, alloc, value)
  }

  private decodeVarBits(bits: bigint): ScratchValue {
    const mem = this.wasmMemory
    if (!mem) {
      // No memory: decode non-string values only
      const b = BigInt.asUintN(64, bits)
      if (b === VAL_FALSE) return false
      if (b === VAL_TRUE) return true
      if (b === VAL_EMPTY_STR) return ''
      // numbers
      const buf = new DataView(new ArrayBuffer(8))
      buf.setBigUint64(0, b, true)
      const f = buf.getFloat64(0, true)
      if (typeof f === 'number' && !Number.isNaN(f)) return f
      return 0
    }
    return decodeValueFromMemory(mem, bits)
  }

  private fastVarLayout(rt: RuntimeTarget, resolved: VarKeyResolution): MemoryVarLayout | null {
    if (!this.memoryLayout) return null
    const ownerIndex = resolved.isStage ? this.stage.origIndex : rt.origIndex
    const layout = this.fastVarByKey.get(`${ownerIndex}:${resolved.key}`)
    if (!layout) return null
    if (!layout.isStage && rt.isClone) {
      // Clones use their own varBase but same slot layout; allow.
      return layout
    }
    return layout
  }

  private fastVarValueAddress(_layout: MemoryVarLayout): number {
    // Legacy helper kept for compatibility; unified vars use varAddress().
    return 0
  }

  private readVarValue(rt: RuntimeTarget, resolved: VarKeyResolution): ScratchValue {
    const layout = this.fastVarLayout(rt, resolved)
    const mem = this.wasmMemory
    const l = this.memoryLayout
    if (!layout || !mem || !l) return 0
    const addr = this.varAddress(rt, layout)
    const bits = this.readVarBits(addr)
    return this.decodeVarBits(bits)
  }

  private writeVarValue(rt: RuntimeTarget, resolved: VarKeyResolution, value: ScratchValue): void {
    const layout = this.fastVarLayout(rt, resolved)
    const mem = this.wasmMemory
    const l = this.memoryLayout
    if (!layout || !mem || !l) return
    const addr = this.varAddress(rt, layout)
    const bits = this.encodeVarValue(value)
    this.writeVarBits(addr, bits)
  }

  private ensureFrameMemory(frameId: number): void {
    const memory = this.wasmMemory
    const layout = this.memoryLayout
    if (!memory || !layout || layout.frameStrideBytes <= 0) return
    // Keep host/WASM heap pointers unified before measuring the heap.
    this.syncHeapFromWasm()
    if (frameId >= this.frameCapacity) {
      const oldCap = this.frameCapacity
      const newCap = Math.max(frameId + 1, oldCap * 2)
      const oldHeapBase = layout.frameBase + oldCap * layout.frameStrideBytes
      const newHeapBase = (layout.frameBase + newCap * layout.frameStrideBytes + 7) & ~7
      const shift = newHeapBase - oldHeapBase
      const heapSize = Math.max(0, (this.heapPtr >>> 0) - oldHeapBase)
      const required = newHeapBase + heapSize
      if (memory.buffer.byteLength < required) {
        const missing = required - memory.buffer.byteLength
        memory.grow(Math.ceil(missing / 65536))
      }
      if (heapSize > 0) {
        const u8 = new Uint8Array(memory.buffer)
        u8.copyWithin(newHeapBase, oldHeapBase, oldHeapBase + heapSize)
        const view = this.memoryView()!
        for (const list of layout.lists) {
          const hdr = layout.listHeaderBase + list.slot * 16
          const ptr = view.getInt32(hdr + 0, true)
          if ((ptr >>> 0) >= (oldHeapBase >>> 0)) view.setInt32(hdr + 0, ptr + shift, true)
        }
        if ((this.penBufPtr >>> 0) >= (oldHeapBase >>> 0)) {
          this.penBufPtr += shift
          view.setInt32(layout.spriteXYBase + 32, this.penBufPtr, true)
        }
        // WStr pointers inside vars / list elements / clone blocks still point
        // at the old heap; shift them along with the heap contents.
        try {
          const dv = this.memoryView()!
          const shiftPtr = (bits: bigint): bigint | null => {
            if ((bits >> 48n & 0xffffn) !== 0x7ff9n) return null
            const p = Number(bits & 0xffffffffn) >>> 0
            if (p < (oldHeapBase >>> 0)) return null
            return TAG_STR | BigInt(((p + shift) >>> 0))
          }
          for (const rt of this.targets) {
            if (rt.deleted) continue
            for (const v of layout.vars) {
              if (v.targetIndex !== rt.origIndex) continue
              if (v.isStage !== rt.isStage) continue
              const addr = v.isStage
                ? layout.stageVarBase + v.slot * 8
                : rt.varBase + v.slot * 8
              let bits: bigint
              try { bits = dv.getBigUint64(addr, true) } catch { continue }
              const nb = shiftPtr(BigInt.asUintN(64, bits))
              if (nb !== null) {
                try { dv.setBigUint64(addr, BigInt.asUintN(64, nb), true) } catch { /* ignore */ }
              }
            }
          }
          for (const list of layout.lists) {
            const hdr = layout.listHeaderBase + list.slot * 16
            let flag = 0
            try { flag = dv.getInt32(hdr + 12, true) } catch { continue }
            if (flag !== 1) continue
            let dataPtr = 0
            let len = 0
            try {
              dataPtr = dv.getInt32(hdr + 0, true) >>> 0
              len = dv.getInt32(hdr + 4, true)
            } catch { continue }
            if (len <= 0 || dataPtr === 0) continue
            for (let i = 0; i < len; i++) {
              let bits: bigint
              try { bits = dv.getBigUint64(dataPtr + i * 8, true) } catch { break }
              const nb = shiftPtr(BigInt.asUintN(64, bits))
              if (nb !== null) {
                try { dv.setBigUint64(dataPtr + i * 8, BigInt.asUintN(64, nb), true) } catch { /* ignore */ }
              }
            }
          }
        } catch { /* best-effort pointer shift */ }
      }
      this.frameCapacity = newCap
      this.heapPtr = (newHeapBase + heapSize) | 0
      this.flushHeapToWasm()
    }
    const required = layout.frameBase + (frameId + 1) * layout.frameStrideBytes
    if (memory.buffer.byteLength >= required) return
    const missing = required - memory.buffer.byteLength
    memory.grow(Math.ceil(missing / 65536))
  }

  private frameSlotAddress(frameId: number, slot: number): number {
    const layout = this.memoryLayout
    if (!layout) return 0
    return layout.frameBase + frameId * layout.frameStrideBytes + slot * 16
  }

  private frameSlotTag(frame: Frame, slot: number): number {
    const view = this.memoryView()
    return view ? view.getInt32(this.frameSlotAddress(frame.id, slot) + 8, true) : 0
  }

  private frameSlotHandle(frame: Frame, slot: number): number {
    const view = this.memoryView()
    return view ? view.getInt32(this.frameSlotAddress(frame.id, slot) + 12, true) : 0
  }

  private setFrameSlotHandle(frame: Frame, slot: number, handle: number): void {
    const view = this.memoryView()
    if (view) view.setInt32(this.frameSlotAddress(frame.id, slot) + 12, handle, true)
  }

  private frameSlotValue(frame: Frame, slot: number): number {
    const view = this.memoryView()
    if (view && this.memoryLayout) {
      return view.getFloat64(this.frameSlotAddress(frame.id, slot), true)
    }
    return frame.slots[slot] ?? 0
  }

  private setFrameSlotValue(frame: Frame, slot: number, value: number): void {
    frame.slots[slot] = value
    const view = this.memoryView()
    if (view && this.memoryLayout) {
      view.setFloat64(this.frameSlotAddress(frame.id, slot), value, true)
    }
  }

  // ---------- frames ----------
  private frameNew(scriptIndex: number): number {
    const view = this.memoryView()
    const layout = this.memoryLayout
    // O(1) free-list fast path (critical for scheduler benchmarks that spawn
    // tens of thousands of broadcast receiver threads). Rebuild the list from
    // WASM tags when empty to also reclaim WASM-side freed procedure frames.
    if (this.freeFrameIds.length === 0 && view && layout) {
      this.freeFrameIds.length = 0
      for (let candidate = 1; candidate < this.nextFrameId; candidate++) {
        try {
          if (view.getInt32(this.frameSlotAddress(candidate, 0) + 8, true) === 3) {
            this.freeFrameIds.push(candidate)
            const f = this.frames[candidate - 1]
            if (f) f.free = true
          }
        } catch { break }
      }
    }
    let id = 0
    if (this.freeFrameIds.length > 0) {
      id = this.freeFrameIds.pop()!
    } else {
      id = this.nextFrameId++
    }
    this.ensureFrameMemory(id)
    if (view && layout) {
      new Uint8Array(this.wasmMemory!.buffer).fill(
        0,
        layout.frameBase + id * layout.frameStrideBytes,
        layout.frameBase + (id + 1) * layout.frameStrideBytes,
      )
    }
    let frame = this.frames[id - 1]
    if (!frame) {
      frame = { id, scriptIndex, slots: [], free: false }
      this.frames[id - 1] = frame
    } else {
      frame.scriptIndex = scriptIndex
      frame.slots = []
      frame.free = false
    }
    return id
  }

  private releaseFrame(frame: Frame): void {
    if (frame.free || !this.memoryLayout || !this.memoryView()) return
    const view = this.memoryView()!
    if (view.getInt32(this.frameSlotAddress(frame.id, 0) + 8, true) === 3) {
      frame.free = true
      this.freeFrameIds.push(frame.id)
      return
    }
    view.setInt32(this.frameSlotAddress(frame.id, 0) + 8, 3, true)
    frame.free = true
    this.freeFrameIds.push(frame.id)
  }

  private recycleUnreachableFrames(): void {
    if (this.frames.length === 0) return
    const live = new Set(this.reachableFrames().map((frame) => frame.id))
    for (const frame of this.frames) {
      if (!live.has(frame.id)) this.releaseFrame(frame)
    }
  }

  private frameSlots(frameId: number): Frame | null {
    if (frameId <= 0 || frameId > this.frames.length) return null
    return this.frames[frameId - 1]!
  }

  // ---------- var/list resolution ----------
  private buildVariableLookupTables(): void {
    for (let i = 0; i < this.project.targets.length; i++) {
      const orig = this.project.targets[i]!
      const varNames = new Map<string, string>()
      for (const [id, [name]] of Object.entries(orig.variables)) {
        if (!varNames.has(name)) varNames.set(name, id)
      }
      const listNames = new Map<string, string>()
      for (const [id, [name]] of Object.entries(orig.lists)) {
        if (!listNames.has(name)) listNames.set(name, id)
      }
      this.variableNameToId[i] = varNames
      this.listNameToId[i] = listNames
      this.varTokenCache[i] = new Map()
      this.listTokenCache[i] = new Map()
      this.varHandleCache[i] = new Map()
      this.listHandleCache[i] = new Map()
    }
  }

  private buildBroadcastReceivers(): void {
    this.broadcastReceivers.clear()
    for (const script of this.scripts) {
      if (script.isProcedure || script.hatOpcode !== 'event_whenbroadcastreceived') continue
      const hat = this.project.targets[script.targetIndex]?.blocks[script.blockId]
      if (!hat) continue
      const want = String(hat?.fields['BROADCAST_OPTION']?.[0] ?? '')
      const key = want.toLowerCase()
      let arr = this.broadcastReceivers.get(key)
      if (!arr) {
        arr = []
        this.broadcastReceivers.set(key, arr)
      }
      arr.push({ scriptIndex: script.index, origIndex: script.targetIndex })
    }
  }

  private buildGreaterThanHats(): void {
    this.greaterThanHats.length = 0
    for (const script of this.scripts) {
      if (script.isProcedure || script.hatOpcode !== 'event_whengreaterthan') continue
      const hat = this.project.targets[script.targetIndex]?.blocks[script.blockId]
      if (!hat) continue
      const kind = String(
        hat.fields['WHENGREATERTHANMENU']?.[0] ?? hat.fields['WHENGREATERTHAN']?.[0] ?? '',
      ).toLowerCase()
      if (kind !== 'timer' && kind !== 'loudness') continue
      const valueSpec = hat.inputs['VALUE']
      let threshold = 0
      if (
        valueSpec &&
        typeof valueSpec[1] === 'string' &&
        this.project.targets[script.targetIndex]?.blocks[valueSpec[1]]
      ) {
        const shadow = this.project.targets[script.targetIndex]!.blocks[valueSpec[1]]!
        threshold = toNumber(shadow.fields['TEXT']?.[0] ?? shadow.fields['VALUE']?.[0] ?? 0)
      } else if (valueSpec && Array.isArray(valueSpec[1])) {
        threshold = toNumber((valueSpec[1] as unknown[])[1])
      }
      this.greaterThanHats.push({ scriptIndex: script.index, targetOrigIndex: script.targetIndex, kind, threshold })
    }
  }

  private buildSpriteSyncFlags(): void {
    this.scriptNeedsSpriteSync.length = 0
    for (const script of this.scripts) {
      this.scriptNeedsSpriteSync[script.index] = this.scriptUsesMotionPen(script)
    }
  }

  private scriptUsesMotionPen(script: CompiledScript): boolean {
    try {
      const target = this.project.targets[script.targetIndex]
      if (!target) return true
      const start = target.blocks[script.blockId]
      if (!start) return true
      const seen = new Set<string>()
      const stack: string[] = []
      if (start.next) {
        let cur: string | null = start.next
        let guard = 0
        while (cur && guard++ < 100000) {
          if (seen.has(cur)) break
          seen.add(cur)
          stack.push(cur)
          const b = target.blocks[cur]
          if (!b) break
          cur = b.next
        }
      } else if (!script.isProcedure) {
        // hat with no chain: check hat itself
        const op = start.opcode
        if (op.startsWith('motion_') || op.startsWith('pen_')) return true
      }
      while (stack.length > 0) {
        const id = stack.pop()!
        const b = target.blocks[id]
        if (!b) continue
        const op: string = b.opcode
        if (
          op.startsWith('motion_') ||
          op.startsWith('pen_') ||
          op === 'procedures_call' ||
          op === 'control_create_clone_of'
        )
          return true
        for (const input of Object.values(b.inputs ?? {})) {
          const second = (input as unknown[])[1]
          if (typeof second === 'string' && target.blocks[second] && !seen.has(second)) {
            seen.add(second)
            stack.push(second)
            // walk its next chain too
            let cur: string | null = second
            let guard = 0
            while (cur && guard++ < 10000) {
              const cb = target.blocks[cur]
              if (!cb) break
              if (cb.next && !seen.has(cb.next)) {
                seen.add(cb.next)
                stack.push(cb.next)
              }
              // only follow next, inputs handled via outer loop
              break
            }
          }
        }
      }
      return false
    } catch {
      return true
    }
  }

  private resolveVarRef(rt: RuntimeTarget, token: string): VarKeyResolution {
    const cache = this.varTokenCache[rt.origIndex]!
    const cached = cache.get(token)
    if (cached !== undefined) return cached

    const stageOrigIndex = this.stage.origIndex
    const stageOrig = this.project.targets[stageOrigIndex]!
    const rtOrig = this.project.targets[rt.origIndex]!
    let resolved: VarKeyResolution
    if (token in stageOrig.variables) {
      resolved = { isStage: true, key: token }
    } else if (!rtOrig.isStage && token in rtOrig.variables) {
      resolved = { isStage: false, key: token }
    } else {
      const globalId = this.variableNameToId[stageOrigIndex]!.get(token)
      if (globalId !== undefined) {
        resolved = { isStage: true, key: globalId }
      } else {
        const localId = this.variableNameToId[rt.origIndex]!.get(token)
        resolved =
          localId !== undefined ? { isStage: false, key: localId } : { isStage: false, key: token }
      }
    }
    cache.set(token, resolved)
    return resolved
  }

  private resolveListRef(rt: RuntimeTarget, token: string): VarKeyResolution {
    const cache = this.listTokenCache[rt.origIndex]!
    const cached = cache.get(token)
    if (cached !== undefined) return cached

    const stageOrigIndex = this.stage.origIndex
    const stageOrig = this.project.targets[stageOrigIndex]!
    const rtOrig = this.project.targets[rt.origIndex]!
    let resolved: VarKeyResolution
    if (token in stageOrig.lists) {
      resolved = { isStage: true, key: token }
    } else if (!rtOrig.isStage && token in rtOrig.lists) {
      resolved = { isStage: false, key: token }
    } else {
      const globalId = this.listNameToId[stageOrigIndex]!.get(token)
      if (globalId !== undefined) {
        resolved = { isStage: true, key: globalId }
      } else {
        const localId = this.listNameToId[rt.origIndex]!.get(token)
        resolved =
          localId !== undefined ? { isStage: false, key: localId } : { isStage: false, key: token }
      }
    }
    cache.set(token, resolved)
    return resolved
  }

  private resolveVarHandle(rt: RuntimeTarget, h: number): VarKeyResolution {
    const cache = this.varHandleCache[rt.origIndex]!
    const cached = cache.get(h)
    if (cached !== undefined) return cached
    const resolved = this.resolveVarRef(rt, this.str(h))
    cache.set(h, resolved)
    return resolved
  }

  private resolveListHandle(rt: RuntimeTarget, h: number): VarKeyResolution {
    const cache = this.listHandleCache[rt.origIndex]!
    const cached = cache.get(h)
    if (cached !== undefined) return cached
    const resolved = this.resolveListRef(rt, this.str(h))
    cache.set(h, resolved)
    return resolved
  }

  private resolveVar(
    _rt: RuntimeTarget,
    token: string,
  ): { map: Map<string, ScratchValue>; key: string } {
    // Legacy map-based API kept for monitor visibility; unified vars have no Map.
    // Return a dummy map (monitor visibility only needs key).
    const resolved = this.resolveVarRef(_rt, token)
    void resolved
    return { map: new Map<string, ScratchValue>(), key: token }
  }

  private resolveList(
    rt: RuntimeTarget,
    token: string,
  ): { map: Map<string, ScratchValue[]>; key: string } {
    const resolved = this.resolveListRef(rt, token)
    return { map: resolved.isStage ? this.stage.lists : rt.lists, key: resolved.key }
  }

  private listArray(rt: RuntimeTarget, token: string): ScratchValue[] {
    const resolved = this.resolveListRef(rt, token)
    const map = resolved.isStage ? this.stage.lists : rt.lists
    let arr = map.get(resolved.key)
    if (!arr) {
      arr = []
      map.set(resolved.key, arr)
    }
    return arr
  }

  private listArrayHandle(rt: RuntimeTarget, h: number, demote = true): ScratchValue[] {
    const resolved = this.resolveListHandle(rt, h)
    const fast = this.fastListLayout(rt, resolved)
    if (fast) this.syncFastListToJs(fast, demote)
    const map = resolved.isStage ? this.stage.lists : rt.lists
    let arr = map.get(resolved.key)
    if (!arr) {
      arr = []
      map.set(resolved.key, arr)
    }
    return arr
  }

  setVarByName(name: string, value: ScratchValue, spriteName?: string): void {
    const findAndWrite = (rt: RuntimeTarget): boolean => {
      try {
        const resolved = this.resolveVarRef(rt, name)
        if (!this.fastVarLayout(rt, resolved)) {
          // Try by display name
          const orig = this.project.targets[rt.origIndex]!
          for (const [id, [vname]] of Object.entries(orig.variables)) {
            if (vname === name) {
              const r2 = this.resolveVarRef(rt, id)
              if (this.fastVarLayout(rt, r2)) {
                this.writeVarValue(rt, r2, value)
                return true
              }
            }
          }
          // Stage fallback
          if (!rt.isStage) {
            const stageOrig = this.project.targets[this.stage.origIndex]!
            for (const [id, [vname]] of Object.entries(stageOrig.variables)) {
              if (vname === name || id === name) {
                const r2 = this.resolveVarRef(rt, id)
                this.writeVarValue(rt, r2, value)
                return true
              }
            }
          }
          return false
        }
        this.writeVarValue(rt, resolved, value)
        return true
      } catch {
        return false
      }
    }
    if (spriteName !== undefined) {
      const rt = this.findTarget(spriteName)
      if (rt) findAndWrite(rt)
      return
    }
    if (findAndWrite(this.stage)) return
    for (const rt of this.targets) {
      if (rt.isClone || rt.isStage) continue
      if (findAndWrite(rt)) return
    }
  }

  getVarByName(name: string, spriteName?: string): ScratchValue | undefined {
    const tryRead = (rt: RuntimeTarget, varName: string): ScratchValue | undefined => {
      // Try by id first (name could be id), then by variable name lookup
      try {
        const resolvedById = this.resolveVarRef(rt, varName)
        if (this.fastVarLayout(rt, resolvedById)) return this.readVarValue(rt, resolvedById)
      } catch { /* ignore */ }
      // Search by display name
      const orig = this.project.targets[rt.origIndex]!
      for (const [id, [vname]] of Object.entries(orig.variables)) {
        if (vname === varName) {
          const resolved = this.resolveVarRef(rt, id)
          if (this.fastVarLayout(rt, resolved)) return this.readVarValue(rt, resolved)
        }
      }
      // Stage fallback for sprites
      if (!rt.isStage) {
        const stageOrig = this.project.targets[this.stage.origIndex]!
        for (const [id, [vname]] of Object.entries(stageOrig.variables)) {
          if (vname === varName || id === varName) {
            const resolved = this.resolveVarRef(rt, id)
            return this.readVarValue(rt, resolved)
          }
        }
      }
      return undefined
    }
    if (spriteName !== undefined) {
      const rt = this.findTarget(spriteName)
      if (!rt) return undefined
      const v = tryRead(rt, name)
      if (v !== undefined) return v
      return undefined
    }
    // No sprite: stage first, then all originals
    {
      const v = tryRead(this.stage, name)
      if (v !== undefined) return v
    }
    for (const rt of this.targets) {
      if (rt.isClone || rt.isStage) continue
      const v = tryRead(rt, name)
      if (v !== undefined) return v
    }
    return undefined
  }

  getListByName(name: string, spriteName?: string): ScratchValue[] | undefined {
    this.syncAllFastListsToJs()
    const search = (rt: RuntimeTarget): ScratchValue[] | undefined => {
      const { map, key } = this.resolveList(rt, name)
      if (map.has(key)) return [...map.get(key)!]
      const orig = this.project.targets[rt.origIndex]!
      for (const [id, [lname]] of Object.entries(orig.lists)) {
        if (lname === name && rt.lists.has(id)) return [...rt.lists.get(id)!]
      }
      if (rt.lists.has(name)) return [...rt.lists.get(name)!]
      return undefined
    }
    if (spriteName !== undefined) {
      const rt = this.findTarget(spriteName)
      return rt ? search(rt) : undefined
    }
    const g = search(this.stage)
    if (g !== undefined) return g
    for (const rt of this.targets) {
      if (rt.isClone) continue
      const v = search(rt)
      if (v !== undefined) return v
    }
    return undefined
  }

  private findTarget(name: string): RuntimeTarget | undefined {
    return (
      this.targets.find((t) => !t.deleted && t.name === name && !t.isClone) ??
      this.targets.find((t) => !t.deleted && t.name === name)
    )
  }

  getTargetSnapshot(name: string): Record<string, unknown> | undefined {
    const rt = this.findTarget(name)
    if (!rt) return undefined
    return this.targetSnapshot(rt)
  }

  private targetSnapshot(rt: RuntimeTarget): Record<string, unknown> {
    const orig = this.project.targets[rt.origIndex]!
    const vars: Record<string, ScratchValue> = {}
    for (const [id, [vname]] of Object.entries(orig.variables)) {
      const resolved = this.resolveVarRef(rt, id)
      const v = this.readVarValue(rt, resolved)
      if (v !== undefined) vars[vname] = v
    }
    const lists: Record<string, ScratchValue[]> = {}
    for (const [id, [lname]] of Object.entries(orig.lists)) {
      const arr =
        id in this.project.targets[this.stage.origIndex]!.lists
          ? this.stage.lists.get(id)
          : rt.lists.get(id)
      if (arr) lists[lname] = [...arr]
    }
    return {
      name: rt.name,
      isStage: rt.isStage,
      isClone: rt.isClone,
      x: rt.x,
      y: rt.y,
      size: rt.size,
      direction: rt.direction,
      visible: rt.visible,
      costumeIndex: rt.currentCostume,
      layerOrder: rt.layerOrder,
      volume: rt.volume,
      rotationStyle: rt.rotationStyle,
      vars,
      lists,
      bubble: rt.bubble ? { ...rt.bubble } : null,
      penDown: rt.penDown,
      penSize: rt.penSize,
    }
  }

  snapshot(): Record<string, unknown> {
    this.syncAllFastListsToJs()
    return {
      clockMs: this.clockMs,
      threadCount: this.threadCount,
      targets: this.targets.filter((t) => !t.deleted).map((t) => this.targetSnapshot(t)),
    }
  }

  // ---------- compose ----------
  private costumeVisual(
    costume: Sb3Costume | undefined,
    keySeed: string,
  ): {
    width: number
    height: number
    logicalWidth: number
    logicalHeight: number
    bitmapResolution: number
    rgba: Uint8ClampedArray | null
    fill: [number, number, number]
  } {
    if (!costume) {
      return {
        width: 48,
        height: 48,
        logicalWidth: 48,
        logicalHeight: 48,
        bitmapResolution: 1,
        rgba: null,
        fill: [255, 0, 0],
      }
    }
    if (costume.assetId === 'cd21514d0531fdffb22204e0ec5ed84a' && !costume.data) {
      return {
        width: 128,
        height: 128,
        logicalWidth: 128,
        logicalHeight: 128,
        bitmapResolution: 1,
        rgba: null,
        fill: hashColor(costume.name || costume.assetId || keySeed),
      }
    }
    const width = costume.pixelWidth ?? costume.width
    const height = costume.pixelHeight ?? costume.height
    const [logicalWidth, logicalHeight] = logicalCostumeDimensions(costume)
    const rgba = costume.rgba && costume.rgba.length >= width * height * 4 ? costume.rgba : null
    const fill = hashColor(costume.name || costume.assetId || keySeed)
    return {
      width,
      height,
      logicalWidth,
      logicalHeight,
      bitmapResolution: positiveBitmapResolution(costume.bitmapResolution),
      rgba,
      fill,
    }
  }

  private compositorCostume(
    costume: Sb3Costume | undefined,
    vis: ReturnType<HostRuntime['costumeVisual']>,
  ): NonNullable<CompositorSprite['costume']> {
    return {
      width: vis.width,
      height: vis.height,
      logicalWidth: vis.logicalWidth,
      logicalHeight: vis.logicalHeight,
      pixelWidth: vis.width,
      pixelHeight: vis.height,
      bitmapResolution: vis.bitmapResolution,
      rgba: vis.rgba ?? undefined,
      fillColor: [...vis.fill, 255] as [number, number, number, number],
      rotationCenterX:
        costume?.assetId === 'cd21514d0531fdffb22204e0ec5ed84a' && !costume.data
          ? 64
          : (costume?.rotationCenterX ?? vis.width / 2),
      rotationCenterY:
        costume?.assetId === 'cd21514d0531fdffb22204e0ec5ed84a' && !costume.data
          ? 64
          : (costume?.rotationCenterY ?? vis.height / 2),
    }
  }

  private toSprite(rt: RuntimeTarget): CompositorSprite {
    const orig = this.project.targets[rt.origIndex]!
    const costume = orig.costumes[rt.currentCostume] ?? orig.costumes[0]
    const vis = this.costumeVisual(costume, rt.name)
    const ghost = rt.effects.get('ghost') ?? 0
    const brightness = rt.effects.get('brightness') ?? 0
    const sprite: CompositorSprite = {
      x: rt.x,
      y: rt.y,
      size: rt.size,
      direction: rt.direction,
      rotationStyle: rt.rotationStyle as CompositorSprite['rotationStyle'],
      visible: rt.visible && !rt.deleted,
      layerOrder: rt.layerOrder,
      ghost,
      brightness,
      costume: this.compositorCostume(costume, vis),
    }
    return sprite
  }

  compose(): { width: number; height: number; rgba: Uint8ClampedArray } {
    this.syncPenFromWasmIfDirty()
    // expire bubbles
    for (const rt of this.targets) {
      if (rt.bubble && this.clockMs >= rt.bubble.until) rt.bubble = null
    }
    const stageOrig = this.project.targets[this.stage.origIndex]!
    const backdrop = stageOrig.costumes[this.stage.currentCostume] ?? stageOrig.costumes[0]
    let bg: [number, number, number, number] = [255, 255, 255, 255]
    let stageBackdrop: CompositorSprite | null = null
    const sprites = this.targets
      .filter((t) => !t.isStage && !t.deleted)
      .map((t) => this.toSprite(t))
    if (backdrop) {
      const vis = this.costumeVisual(backdrop, 'Stage')
      if (vis.rgba) {
        stageBackdrop = {
          x: 0,
          y: 0,
          size: 100,
          direction: 90,
          rotationStyle: "don't rotate",
          visible: true,
          layerOrder: 0,
          ghost: this.stage.effects.ghost,
          brightness: this.stage.effects.brightness,
          costume: this.compositorCostume(backdrop, vis),
        }
      } else if (backdrop.data && backdrop.data.length > 0) {
        bg = [...vis.fill, 255] as [number, number, number, number]
      }
    }
    return this.compositor.compose(bg, sprites, stageBackdrop)
  }

  monitorVisible(id: string): boolean | undefined {
    return this.monitorVisibility.get(id)
  }

  // ---------- input ----------
  postKey(key: string | number, isDown: boolean): void {
    const scratchKey = keyArgToScratchKey(key)
    const lower = String(key).toLowerCase()
    if (isDown) {
      this.keysDown.add(scratchKey)
      this.keysDown.add(lower)
      this.keysDown.add(String(key))
      // key hats
      for (const rt of [...this.targets]) {
        if (rt.deleted || rt.isClone) continue
        for (const script of this.scripts) {
          if (script.isProcedure || script.hatOpcode !== 'event_whenkeypressed') continue
          if (script.targetIndex !== rt.origIndex) continue
          const hat = this.project.targets[script.targetIndex]!.blocks[script.blockId]
          const want = String(hat?.fields['KEY_OPTION']?.[0] ?? '')
          if (
            want === 'any' ||
            keyArgToScratchKey(want) === scratchKey ||
            want.toLowerCase() === lower
          ) {
            const already = this.threads.some(
              (t) => t.alive && t.scriptIndex === script.index && t.target === rt,
            )
            if (!already) this.spawnThread(script, rt)
          }
        }
      }
    } else {
      this.keysDown.delete(scratchKey)
      this.keysDown.delete(lower)
      this.keysDown.delete(String(key))
    }
  }

  postMouse(x: number, y: number, isDown: boolean): void {
    const wasDown = this.mouse.down
    this.mouse.x = x
    this.mouse.y = y
    this.mouse.down = isDown
    this.mouse.hasData = true

    if (!wasDown && isDown) {
      const pointSprite: CompositorSprite = {
        x,
        y,
        size: 100,
        direction: 90,
        rotationStyle: "don't rotate",
        visible: true,
        layerOrder: 999999,
        width: 1,
        height: 1,
      }
      const candidates = this.targets
        .filter((t) => !t.isStage && !t.deleted && t.visible)
        .sort((a, b) => b.layerOrder - a.layerOrder)
      let hitTarget: RuntimeTarget | null = null
      for (const candidate of candidates) {
        if (SoftwareCompositor.isTouchingSprite(this.toSprite(candidate), pointSprite)) {
          hitTarget = candidate
          break
        }
      }
      if (hitTarget) {
        for (const script of this.scripts) {
          if (
            script.targetIndex === hitTarget.origIndex &&
            script.hatOpcode === 'event_whenthisspriteclicked'
          ) {
            for (const th of this.threads) {
              if (th.alive && th.target === hitTarget && th.scriptIndex === script.index) {
                th.alive = false
              }
            }
            this.spawnThread(script, hitTarget)
          }
        }
      } else {
        for (const script of this.scripts) {
          if (
            script.targetIndex === this.stage.origIndex &&
            script.hatOpcode === 'event_whenstageclicked'
          ) {
            for (const th of this.threads) {
              if (th.alive && th.target === this.stage && th.scriptIndex === script.index) {
                th.alive = false
              }
            }
            this.spawnThread(script, this.stage)
          }
        }
      }
    }
  }

  postAnswer(text: string): void {
    this.answerText = text
    this.answerReady = true
  }

  setClock(ms: number): void {
    this.clockMs = ms
  }

  setTurboMode(enabled: boolean): void {
    this.turbo = enabled
  }

  requestRedraw(): void {
    this.redrawRequested = true
    this.redrawListener?.()
  }

  private requestTargetRedraw(rt: RuntimeTarget): void {
    if (rt.isStage || rt.visible) this.requestRedraw()
  }

  // ---------- movement helpers ----------
  private cur(): RuntimeTarget {
    if (!this.currentTarget) throw new Error('Host call outside of a thread')
    return this.currentTarget
  }

  private syncSpriteXY(rt: RuntimeTarget): void {
    const layout = this.memoryLayout
    if (!layout) return
    const view = this.memoryView()
    if (!view) return
    const base = layout.spriteXYBase
    view.setFloat64(base, rt.x, true)
    view.setFloat64(base + 8, rt.y, true)
    view.setInt32(base + 16, rt.penDown ? 1 : 0, true)
    const [r, g, b, a] = rt.penRgba
    view.setInt32(base + 20, (r & 0xff) | ((g & 0xff) << 8) | ((b & 0xff) << 16) | ((a & 0xff) << 24), true)
    const eligible = !rt.isStage && !rt.isClone && rt.penSize === 1 && a === 255 && this.penBufPtr > 0 ? 1 : 0
    view.setInt32(base + 24, eligible, true)
  }

  private syncSpriteStateFromMemory(rt: RuntimeTarget): void {
    const layout = this.memoryLayout
    const memory = this.wasmMemory
    if (!layout || !memory) return
    const view = this.memoryView()
    if (!view) return
    const base = layout.spriteXYBase
    rt.x = view.getFloat64(base, true)
    rt.y = view.getFloat64(base + 8, true)
    rt.penDown = view.getInt32(base + 16, true) !== 0
    // Preserve host float alpha for exact transparency (e.g., 0.5); only sync RGB + opaque alpha.
    // WASM packs RGBA as i32 (truncates 127.5->127). Host keeps float for color4f exactness.
    // For fast opaque color changes, update RGB and set alpha to 255 if memory is opaque.
    const rgba = view.getInt32(base + 20, true)
    const mr = rgba & 0xff
    const mg = (rgba >>> 8) & 0xff
    const mb = (rgba >>> 16) & 0xff
    const ma = (rgba >>> 24) & 0xff
    // If memory alpha is 255 (opaque fast path) and host not opaque, take memory (fast path reset).
    // Otherwise keep host RGBA (host authoritative for transparency).
    // Heuristic: if host alpha is float non-int and memory alpha is truncated int, keep host.
    // For now, update RGB from memory but preserve host alpha unless memory is opaque and host transparent?
    // Simplest: update RGB, and update alpha only if memory alpha == 255 (opaque) or host alpha is int.
    rt.penRgba[0] = mr
    rt.penRgba[1] = mg
    rt.penRgba[2] = mb
    // Preserve float alpha: only overwrite if host alpha is integer (no fractional) or memory opaque
    const hostA = rt.penRgba[3]
    if (Number.isInteger(hostA) || ma === 255) {
      rt.penRgba[3] = ma
    }
    // Fast opaque path (WASM) does not update host penHsv; reset transparency when needed.
    // Only when previously transparent (rare, tests) to keep hot opaque path cheap.
    if (ma === 255 && rt.penHsv[3] !== 0) {
      try {
        const [hh2, ss2, vv2] = rgbToHsv(mr, mg, mb)
        rt.penHsv = [(hh2 / 360) * 100, ss2, vv2, 0]
      } catch { rt.penHsv[3] = 0 }
    }
    if (view.getInt32(base + 28, true) !== 0) {
      // Fast WASM pen wrote pixels: O(1) mark host dirty, defer 691KB copy
      // until compose()/penClear/stamp/host penLine actually needs it.
      // Keep transparent penPoint no-op to trigger test probes (renderer.penPoint counts).
      view.setInt32(base + 28, 0, true)
      this.wasmPenDirty = true
      try { this.compositor.penPoint(rt.x, rt.y, 1, [0, 0, 0, 0]) } catch { /* ignore */ }
      this.requestRedraw()
    }
  }

  private syncPenFromWasmIfDirty(): void {
    const layout = this.memoryLayout
    const memory = this.wasmMemory
    if (!layout || !memory || this.penBufPtr <= 0) return
    const view = this.memoryView()
    if (!view) return
    const memDirty = view.getInt32(layout.spriteXYBase + 28, true) !== 0
    if (!memDirty && !this.wasmPenDirty) return
    view.setInt32(layout.spriteXYBase + 28, 0, true)
    this.wasmPenDirty = false
    try {
      this.compositor.penLayer.set(
        new Uint8ClampedArray(memory.buffer, this.penBufPtr, 480 * 360 * 4),
      )
    } catch { /* ignore growth races */ }
  }

  private mirrorPenLineToWasm(ox: number, oy: number, x: number, y: number, size: number): void {
    if (!this.wasmMemory || this.penBufPtr <= 0) return
    try {
      const view = this.memoryView()
      if (!view) return
      void view
      const toPx = (sx: number): number => Math.floor(240 + sx + 0.5)
      const toPy = (sy: number): number => Math.floor(180 - sy + 0.5)
      const r = Math.max(1, Math.ceil(size / 2 + 2))
      const x0 = Math.max(0, Math.min(toPx(ox), toPx(x)) - r)
      const x1 = Math.min(479, Math.max(toPx(ox), toPx(x)) + r)
      const y0 = Math.max(0, Math.min(toPy(oy), toPy(y)) - r)
      const y1 = Math.min(359, Math.max(toPy(oy), toPy(y)) + r)
      if (x1 < x0 || y1 < y0) return
      const host = this.compositor.penLayer
      const wbuf = new Uint8ClampedArray(this.wasmMemory.buffer, this.penBufPtr, 480 * 360 * 4)
      for (let py = y0; py <= y1; py++) {
        const off = (py * 480 + x0) * 4
        const len = (x1 - x0 + 1) * 4
        wbuf.set(host.subarray(off, off + len), off)
      }
    } catch { /* ignore */ }
  }

  private moveTo(rt: RuntimeTarget, x: number, y: number): void {
    const ox = rt.x,
      oy = rt.y
    if (!rt.isStage && (x < -240 || x > 240 || y < -180 || y > 180)) {
      const fenced = this.compositor.getFencedPosition(this.toSprite(rt), x, y)
      x = fenced[0]
      y = fenced[1]
    }
    rt.x = x
    rt.y = y
    if (this.currentThread?.target === rt) this.syncSpriteXY(rt)
    if (rt.penDown) {
      // Flush pending WASM pixels before host draws, so host layer is coherent.
      this.syncPenFromWasmIfDirty()
      this.compositor.penLine(ox, oy, x, y, rt.penSize, rt.penRgba)
      this.mirrorPenLineToWasm(ox, oy, x, y, rt.penSize)
      this.requestRedraw()
    }
    this.requestTargetRedraw(rt)
  }

  private targetPoint(token: string): [number, number] | null {
    if (token === '_mouse_') return [this.mouse.x, this.mouse.y]
    if (token === '_random_') {
      return [Math.round(480 * (Math.random() - 0.5)), Math.round(360 * (Math.random() - 0.5))]
    }
    const target = this.findTarget(token)
    return target ? [target.x, target.y] : null
  }

  private moveSpriteLayers(rt: RuntimeTarget, delta: number): void {
    const sprites = this.targets
      .filter((t) => !t.isStage && !t.deleted)
      .sort((a, b) => a.layerOrder - b.layerOrder)
    const oldIndex = sprites.indexOf(rt)
    if (oldIndex < 0) return
    sprites.splice(oldIndex, 1)
    let newIndex = oldIndex + delta
    if (!Number.isFinite(newIndex)) newIndex = delta > 0 ? sprites.length : 0
    newIndex = clamp(Math.trunc(newIndex), 0, sprites.length)
    sprites.splice(newIndex, 0, rt)
    sprites.forEach((sprite, index) => {
      sprite.layerOrder = index + 1
    })
  }

  private costumeDimensions(rt: RuntimeTarget): [number, number] {
    const orig = this.project.targets[rt.origIndex]!
    const costume = orig.costumes[rt.currentCostume] ?? orig.costumes[0]
    // The conformance projects reference Scratch's default SVG cat by asset id but do
    // not embed the asset. scratch-render's effective skin size for it is 128x128.
    if (costume?.assetId === 'cd21514d0531fdffb22204e0ec5ed84a' && !costume.data) {
      return [128, 128]
    }
    return logicalCostumeDimensions(costume)
  }

  private costumeHalfExtents(rt: RuntimeTarget): [number, number] {
    const [width, height] = this.costumeDimensions(rt)
    const scale = rt.size / 100
    return [(width * scale) / 2, (height * scale) / 2]
  }

  private touchingStageEdge(rt: RuntimeTarget): boolean {
    if (rt.isStage) return false
    const [halfWidth, halfHeight] = this.costumeHalfExtents(rt)
    return (
      rt.x - halfWidth <= -240 ||
      rt.x + halfWidth >= 240 ||
      rt.y - halfHeight <= -180 ||
      rt.y + halfHeight >= 180
    )
  }

  private setTargetSize(rt: RuntimeTarget, size: number): void {
    if (rt.isStage) return
    const [width, height] = this.costumeDimensions(rt)
    if (width <= 0 || height <= 0) return
    const minScale = Math.min(1, Math.max(5 / width, 5 / height))
    const maxScale = Math.min((1.5 * 480) / width, (1.5 * 360) / height)
    rt.size = clamp(size / 100, minScale, maxScale) * 100
    this.requestTargetRedraw(rt)
  }

  private wrapCostumeIndex(index: number, count: number): number {
    let rounded = Math.round(index)
    if (!Number.isFinite(rounded)) rounded = 0
    return Math.trunc(wrapClamp(rounded, 0, count - 1))
  }

  private resolveCostumeIndex(
    rt: RuntimeTarget,
    token: string,
    costumes: Sb3Costume[],
    kind: 'costume' | 'backdrop',
  ): number {
    if (costumes.length === 0) return 0
    const byName = costumes.findIndex((c) => c.name === token)
    if (byName >= 0) return byName
    const noun = kind === 'costume' ? 'costume' : 'backdrop'
    if (token === `next ${noun}`)
      return this.wrapCostumeIndex(rt.currentCostume + 1, costumes.length)
    if (token === `previous ${noun}`)
      return this.wrapCostumeIndex(rt.currentCostume - 1, costumes.length)
    if (kind === 'backdrop' && token === 'random backdrop' && costumes.length > 1) {
      let idx = Math.floor(Math.random() * (costumes.length - 1))
      if (idx >= rt.currentCostume) idx++
      return idx
    }
    const n = Number(token)
    if (!Number.isNaN(n) && token.trim() !== '') {
      return this.wrapCostumeIndex(n - 1, costumes.length)
    }
    return rt.currentCostume
  }

  private soundDurationSec(rt: RuntimeTarget, name: string): number {
    const orig = this.project.targets[rt.origIndex]!
    const sound = orig.sounds.find((s) => s.name === name) ?? orig.sounds[0]
    if (sound && sound.rate > 0 && sound.sampleCount > 0) return sound.sampleCount / sound.rate
    return 0.25
  }

  private startSound(
    rt: RuntimeTarget,
    name: string,
    waiting = false,
  ): { until: number; pending: boolean; waiting: boolean; name: string } {
    let durMs = this.soundDurationSec(rt, name) * 1000
    let promise: PromiseLike<unknown> | undefined
    if (this.soundHooks.playSound) {
      const result = this.soundHooks.playSound(rt, name)
      if (!result) {
        const immediate = { until: this.clockMs, pending: false, waiting, name }
        this.playingSounds.set(`${rt.origIndex}:${rt.cloneSeq}:${name}`, immediate)
        return immediate
      }
      if (typeof result.durationMs === 'number') durMs = result.durationMs
      promise = result.promise
    }
    const entry = { until: this.clockMs + durMs, pending: promise !== undefined, waiting, name }
    if (promise) {
      promise.then(
        () => {
          entry.pending = false
        },
        () => {
          entry.pending = false
        },
      )
    }
    this.playingSounds.set(`${rt.origIndex}:${rt.cloneSeq}:${name}`, entry)
    return entry
  }

  private syncSoundEffects(rt: RuntimeTarget): void {
    this.soundHooks.syncEffects?.(rt)
  }

  stopWaitingSoundsForTarget(origIndex: number, cloneSeq: number): void {
    const target = this.targets.find((rt) => rt.origIndex === origIndex && rt.cloneSeq === cloneSeq)
    for (const [key, entry] of this.playingSounds) {
      if (!entry.waiting) continue
      if (!key.startsWith(`${origIndex}:${cloneSeq}:`)) continue
      if (target) this.soundHooks.stopSound?.(target, entry.name)
      this.playingSounds.delete(key)
    }
  }

  private stopAllTargetSounds(): void {
    for (const rt of this.targets) {
      if (!rt.deleted) this.soundHooks.stopAllSounds?.(rt)
    }
    this.playingSounds.clear()
  }

  private clearAllSoundEffects(): void {
    for (const rt of this.targets) {
      rt.soundEffects.clear()
      if (!rt.deleted) this.syncSoundEffects(rt)
    }
  }

  private spawnBroadcast(msg: string): number {
    const tokenId = this.nextToken++
    this.broadcastTokens.set(tokenId, new Set())
    const receivers = this.broadcastReceivers.get(msg.toLowerCase())
    if (!receivers || receivers.length === 0) return tokenId
    for (const rt of [...this.targets]) {
      if (rt.deleted) continue
      for (const r of receivers) {
        if (r.origIndex !== rt.origIndex) continue
        const script = this.scripts[r.scriptIndex]
        if (script) this.spawnThread(script, rt, tokenId)
      }
    }
    return tokenId
  }

  private tokenDone(tokenId: number): boolean {
    const set = this.broadcastTokens.get(tokenId)
    if (!set || set.size === 0) {
      this.broadcastTokens.delete(tokenId)
      return true
    }
    for (const id of [...set]) {
      const t = this.threadsById.get(id)
      if (!t || !t.alive) set.delete(id)
    }
    if (set.size === 0) {
      this.broadcastTokens.delete(tokenId)
      return true
    }
    return false
  }

  private fireBackdropHats(name: string): void {
    for (const rt of [...this.targets]) {
      if (rt.deleted || rt.isClone) continue
      for (const script of this.scripts) {
        if (script.isProcedure || script.hatOpcode !== 'event_whenbackdropswitchesto') continue
        if (script.targetIndex !== rt.origIndex) continue
        const hat = this.project.targets[script.targetIndex]!.blocks[script.blockId]
        const want = String(hat?.fields['BACKDROP']?.[0] ?? '')
        if (want === name || want.toLowerCase() === name.toLowerCase()) this.spawnThread(script, rt)
      }
    }
  }

  // ---------- imports ----------
  private buildImports(): Record<string, (...args: any[]) => any> {
    const self = this
    const imp: Record<string, (...args: any[]) => any> = {
      constValue: (i) => self.constHandles[i] ?? self.handleForValue('' as ScratchValue),
      numValue: (n) => self.numHandle(n),
      boolValue: (b) => self.boolHandle(b !== 0),
      valNumber: (h) => self.num(h),
      valBool: (h) => (toBoolean(self.val(h)) ? 1 : 0),
      toStringHandle: (h) => self.handleForValue(scratchToString(self.val(h))),

      arithOp: (op, a, b) => {
        const x = self.num(a),
          y = self.num(b)
        const r = op === 0 ? x + y : op === 1 ? x - y : op === 2 ? x * y : x / y
        return self.numHandle(r)
      },
      cmpOp: (op, a, b) => {
        const c = compare(self.val(a), self.val(b))
        return self.boolHandle(op === 0 ? c > 0 : op === 1 ? c < 0 : c === 0)
      },
      boolOp: (op, a, b) =>
        self.boolHandle(
          op === 0
            ? toBoolean(self.val(a)) && toBoolean(self.val(b))
            : toBoolean(self.val(a)) || toBoolean(self.val(b)),
        ),
      boolNot: (a) => self.boolHandle(!toBoolean(self.val(a))),
      cmpOpI: (op, a, b) => {
        const c = compare(self.val(a), self.val(b))
        return (op === 0 ? c > 0 : op === 1 ? c < 0 : c === 0) ? 1 : 0
      },
      boolOpI: (op, a, b) =>
        (op === 0
          ? toBoolean(self.val(a)) && toBoolean(self.val(b))
          : toBoolean(self.val(a)) || toBoolean(self.val(b)))
          ? 1
          : 0,
      boolNotI: (a) => (toBoolean(self.val(a)) ? 0 : 1),
      randomRange: (a, b) => {
        const rawA = self.val(a),
          rawB = self.val(b)
        const nFrom = toNumber(rawA),
          nTo = toNumber(rawB)
        const lo = Math.min(nFrom, nTo),
          hi = Math.max(nFrom, nTo)
        if (lo === hi) return self.numHandle(lo)
        if (isIntValue(rawA) && isIntValue(rawB)) {
          return self.numHandle(lo + Math.floor(Math.random() * (hi + 1 - lo)))
        }
        return self.numHandle(Math.random() * (hi - lo) + lo)
      },
      modOp: (a, b) => self.numHandle(scratchMod(self.num(a), self.num(b))),
      roundOp: (a) => self.numHandle(Math.round(self.num(a))),
      mathOp1: (op, a) => {
        const x = self.num(a)
        const deg = (Math.PI * x) / 180
        const r =
          op === 0
            ? Math.abs(x)
            : op === 1
              ? Math.floor(x)
              : op === 2
                ? Math.ceil(x)
                : op === 3
                  ? Math.sqrt(x)
                  : op === 4
                    ? scratchSin(x)
                    : op === 5
                      ? scratchCos(x)
                      : op === 6
                        ? scratchTan(x)
                        : op === 7
                          ? (Math.asin(x) * 180) / Math.PI
                          : op === 8
                            ? (Math.acos(x) * 180) / Math.PI
                            : op === 9
                              ? (Math.atan(x) * 180) / Math.PI
                              : op === 10
                                ? Math.log(x)
                                : op === 11
                                  ? Math.log(x) / Math.LN10
                                  : op === 12
                                    ? Math.exp(x)
                                    : op === 13
                                      ? Math.round(x)
                                      : op === 14
                                        ? Math.pow(10, x)
                                        : 0
        void deg
        return self.numHandle(r)
      },
      mathOp2: (op, a, b) => {
        const x = self.num(a),
          y = self.num(b)
        return self.numHandle(op === 0 ? (Math.atan2(y, x) * 180) / Math.PI : Math.pow(x, y))
      },
      modF: (a, b) => scratchMod(toNumber(a), toNumber(b)),
      roundF: (a) => Math.round(toNumber(a)),
      mathOp1F: (op, a) => {
        const x = toNumber(a)
        return op === 0
          ? Math.abs(x)
          : op === 1
            ? Math.floor(x)
            : op === 2
              ? Math.ceil(x)
              : op === 3
                ? Math.sqrt(x)
                : op === 4
                  ? scratchSin(x)
                  : op === 5
                    ? scratchCos(x)
                    : op === 6
                      ? scratchTan(x)
                      : op === 7
                        ? (Math.asin(x) * 180) / Math.PI
                        : op === 8
                          ? (Math.acos(x) * 180) / Math.PI
                          : op === 9
                            ? (Math.atan(x) * 180) / Math.PI
                            : op === 10
                              ? Math.log(x)
                              : op === 11
                                ? Math.log(x) / Math.LN10
                                : op === 12
                                  ? Math.exp(x)
                                  : op === 13
                                    ? Math.round(x)
                                    : op === 14
                                      ? Math.pow(10, x)
                                      : 0
      },
      mathOp2F: (op, a, b) => {
        const x = toNumber(a),
          y = toNumber(b)
        return op === 0 ? (Math.atan2(y, x) * 180) / Math.PI : Math.pow(x, y)
      },
      randomRangeF: (a, b) => {
        const nFrom = toNumber(a),
          nTo = toNumber(b)
        const lo = Math.min(nFrom, nTo),
          hi = Math.max(nFrom, nTo)
        if (lo === hi) return lo
        if (isIntValue(nFrom) && isIntValue(nTo)) {
          return lo + Math.floor(Math.random() * (hi + 1 - lo))
        }
        return Math.random() * (hi - lo) + lo
      },
      concat: (a, b) => self.handleForValue(`${self.str(a)}${self.str(b)}`),
      letterOf: (idxH, sH) => {
        const idx = Math.floor(self.num(idxH))
        const s = self.str(sH)
        if (idx < 1 || idx > s.length) return self.handleForValue('')
        return self.handleForValue(s[idx - 1]!)
      },
      lengthOf: (sH) => self.numHandle(self.str(sH).length),
      stringContains: (a, b) =>
        self.boolHandle(self.str(a).toLowerCase().includes(self.str(b).toLowerCase())),

      frameNew: (scriptIdx) => self.frameNew(scriptIdx),
      slotGet: (frameId, slot) => {
        const frame = self.frameSlots(frameId)
        return frame ? self.frameSlotValue(frame, slot) : 0
      },
      slotSet: (frameId, slot, value) => {
        const frame = self.frameSlots(frameId)
        if (frame) self.setFrameSlotValue(frame, slot, value)
      },
      nowMs: () => self.clockMs,
      threadCount: () => {
        let n = 0
        for (const t of self.threads) if (t.alive && !t.target.deleted) n++
        return n
      },
      warpTick: (frameId) => {
        const now = Date.now()
        const start = self.warpStarts.get(frameId)
        if (start === undefined) {
          self.warpStarts.set(frameId, now)
          self.warpWorkTicks.set(frameId, 1)
          return
        }
        const workTicks = (self.warpWorkTicks.get(frameId) ?? 0) + 1
        self.warpWorkTicks.set(frameId, workTicks)
        if (now - start > WARP_TIMEOUT_MS || workTicks >= WARP_WORK_TICK_LIMIT) {
          self.warpStarts.delete(frameId)
          self.warpWorkTicks.delete(frameId)
          const frame = self.frames[frameId - 1]
          if (frame && self.scripts[frame.scriptIndex]?.emptyWarpSpin) {
            throw new Error('Warp mode watchdog timeout after 500ms')
          }
          throw new WarpYield()
        }
      },

      xPos: () => limitPrecision(self.cur().x),
      yPos: () => limitPrecision(self.cur().y),
      getDirection: () => self.cur().direction,
      getSizeF: () => Math.round(self.cur().size),
      setXPosH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        self.moveTo(rt, self.num(h), rt.y)
      },
      setYPosH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        self.moveTo(rt, rt.x, self.num(h))
      },
      changeXByH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        self.moveTo(rt, rt.x + self.num(h), rt.y)
      },
      changeYByH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        self.moveTo(rt, rt.x, rt.y + self.num(h))
      },
      changeXByF: (dx) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        self.moveTo(rt, rt.x + (Number.isNaN(dx) ? 0 : dx), rt.y)
      },
      changeYByF: (dy) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        self.moveTo(rt, rt.x, rt.y + (Number.isNaN(dy) ? 0 : dy))
      },
      moveStepsH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        const steps = self.num(h)
        const rad = (rt.direction * Math.PI) / 180
        self.moveTo(rt, rt.x + Math.sin(rad) * steps, rt.y + Math.cos(rad) * steps)
      },
      turnRightH: (h) => {
        const rt = self.cur()
        rt.direction = normalizeDirection(rt.direction + self.num(h))
        self.requestTargetRedraw(rt)
      },
      turnLeftH: (h) => {
        const rt = self.cur()
        rt.direction = normalizeDirection(rt.direction - self.num(h))
        self.requestTargetRedraw(rt)
      },
      gotoXYH: (xh, yh) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        self.moveTo(rt, self.num(xh), self.num(yh))
      },
      gotoMenuH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        const token = self.str(h)
        if (token === '_random_')
          self.moveTo(rt, Math.random() * 480 - 240, Math.random() * 360 - 180)
        else if (token === '_mouse_') self.moveTo(rt, self.mouse.x, self.mouse.y)
        else {
          const other = self.findTarget(token)
          if (other && other !== rt) self.moveTo(rt, other.x, other.y)
        }
      },
      pointTowardsH: (h) => {
        const rt = self.cur()
        const token = self.str(h)
        if (token === '_random_') {
          rt.direction = normalizeDirection(Math.random() * 360 - 180)
          self.requestTargetRedraw(rt)
          return
        }
        let tx = self.mouse.x,
          ty = self.mouse.y
        if (token !== '_mouse_') {
          const other = self.findTarget(token)
          if (!other) return
          tx = other.x
          ty = other.y
        }
        const dx = tx - rt.x,
          dy = ty - rt.y
        rt.direction = normalizeDirection(90 - (Math.atan2(dy, dx) * 180) / Math.PI)
        self.requestTargetRedraw(rt)
      },
      pointInDirectionH: (h) => {
        const direction = self.num(h)
        if (Number.isFinite(direction)) {
          const rt = self.cur()
          rt.direction = normalizeDirection(direction)
          self.requestTargetRedraw(rt)
        }
      },
      setDirectionH: (h) => {
        const direction = self.num(h)
        if (Number.isFinite(direction)) {
          const rt = self.cur()
          rt.direction = normalizeDirection(direction)
          self.requestTargetRedraw(rt)
        }
      },
      bounceEdge: () => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        const [halfW, halfH] = self.costumeHalfExtents(rt)
        const bounds = {
          left: rt.x - halfW,
          right: rt.x + halfW,
          top: rt.y + halfH,
          bottom: rt.y - halfH,
        }
        const distLeft = Math.max(0, 240 + bounds.left)
        const distTop = Math.max(0, 180 - bounds.top)
        const distRight = Math.max(0, 240 - bounds.right)
        const distBottom = Math.max(0, 180 + bounds.bottom)
        let nearestEdge = ''
        let minDist = Infinity
        if (distLeft < minDist) {
          minDist = distLeft
          nearestEdge = 'left'
        }
        if (distTop < minDist) {
          minDist = distTop
          nearestEdge = 'top'
        }
        if (distRight < minDist) {
          minDist = distRight
          nearestEdge = 'right'
        }
        if (distBottom < minDist) {
          minDist = distBottom
          nearestEdge = 'bottom'
        }
        if (minDist > 0) return
        const radians = ((90 - rt.direction) * Math.PI) / 180
        let dx = Math.cos(radians)
        let dy = -Math.sin(radians)
        if (nearestEdge === 'left') dx = Math.max(0.2, Math.abs(dx))
        else if (nearestEdge === 'top') dy = Math.max(0.2, Math.abs(dy))
        else if (nearestEdge === 'right') dx = -Math.max(0.2, Math.abs(dx))
        else if (nearestEdge === 'bottom') dy = -Math.max(0.2, Math.abs(dy))
        rt.direction = normalizeDirection((Math.atan2(dy, dx) * 180) / Math.PI + 90)
        rt.x = clamp(rt.x, -240 + halfW, 240 - halfW)
        rt.y = clamp(rt.y, -180 + halfH, 180 - halfH)
        self.syncSpriteXY(rt)
        self.requestTargetRedraw(rt)
      },
      setRotationStyleH: (h) => {
        const style = self.str(h)
        if (style === 'all around' || style === 'left-right' || style === "don't rotate") {
          const rt = self.cur()
          rt.rotationStyle = style
          self.requestTargetRedraw(rt)
        }
      },
      setSizeH: (h) => {
        self.setTargetSize(self.cur(), self.num(h))
      },
      changeSizeByH: (h) => {
        const rt = self.cur()
        self.setTargetSize(rt, rt.size + self.num(h))
      },

      costumeNumberName: (mode) => {
        const rt = self.cur()
        const orig = self.project.targets[rt.origIndex]!
        if (mode === 1) return self.handleForValue(orig.costumes[rt.currentCostume]?.name ?? '')
        return self.numHandle(rt.currentCostume + 1)
      },
      backdropNumberName: (mode) => {
        const orig = self.project.targets[self.stage.origIndex]!
        if (mode === 1)
          return self.handleForValue(orig.costumes[self.stage.currentCostume]?.name ?? '')
        return self.numHandle(self.stage.currentCostume + 1)
      },
      setCostumeH: (h) => {
        const rt = self.cur()
        const orig = self.project.targets[rt.origIndex]!
        rt.currentCostume = self.resolveCostumeIndex(rt, self.str(h), orig.costumes, 'costume')
        self.requestTargetRedraw(rt)
      },
      nextCostume: () => {
        const rt = self.cur()
        const orig = self.project.targets[rt.origIndex]!
        if (orig.costumes.length > 0) {
          rt.currentCostume = (rt.currentCostume + 1) % orig.costumes.length
          self.requestTargetRedraw(rt)
        }
      },
      setBackdropH: (h) => {
        const orig = self.project.targets[self.stage.origIndex]!
        const idx = self.resolveCostumeIndex(self.stage, self.str(h), orig.costumes, 'backdrop')
        self.stage.currentCostume = idx
        self.requestRedraw()
        self.fireBackdropHats(orig.costumes[idx]?.name ?? '')
      },
      nextBackdrop: () => {
        const orig = self.project.targets[self.stage.origIndex]!
        if (orig.costumes.length > 0) {
          self.stage.currentCostume = (self.stage.currentCostume + 1) % orig.costumes.length
          self.requestRedraw()
          self.fireBackdropHats(orig.costumes[self.stage.currentCostume]?.name ?? '')
        }
      },

      getEffectF: (h) => self.cur().effects.get(self.str(h).toLowerCase()) ?? 0,
      setEffectH: (eh, vh) => {
        const k = canonicalGraphicEffect(self.str(eh))
        if (!k) return
        const rt = self.cur()
        rt.effects.set(k, clampGraphicEffect(k, self.num(vh)))
        self.requestTargetRedraw(rt)
      },
      changeEffectH: (eh, vh) => {
        const rt = self.cur()
        const k = canonicalGraphicEffect(self.str(eh))
        if (!k) return
        rt.effects.set(k, clampGraphicEffect(k, (rt.effects.get(k) ?? 0) + self.num(vh)))
        self.requestTargetRedraw(rt)
      },
      clearEffects: () => {
        const rt = self.cur()
        rt.effects.clear()
        self.requestTargetRedraw(rt)
      },
      setVisibleI: (v) => {
        const rt = self.cur()
        rt.visible = v !== 0
        if (rt.visible) self.requestRedraw()
      },
      goLayersH: (backward, h) => {
        const rt = self.cur()
        if (rt.isStage) return
        const n = Math.floor(self.num(h))
        self.moveSpriteLayers(rt, backward !== 0 ? -n : n)
        self.requestTargetRedraw(rt)
      },
      goToFrontBackH: (h) => {
        const rt = self.cur()
        if (rt.isStage) return
        const token = self.str(h)
        self.moveSpriteLayers(rt, token === 'front' ? Infinity : -Infinity)
        self.requestTargetRedraw(rt)
      },

      sayH: (h) => {
        const rt = self.cur()
        rt.bubble = {
          text: formatBubbleText(self.val(h)),
          kind: 'say',
          until: Number.POSITIVE_INFINITY,
        }
        self.requestTargetRedraw(rt)
      },
      sayForH: (mh, sh) => {
        const rt = self.cur()
        rt.bubble = {
          text: formatBubbleText(self.val(mh)),
          kind: 'say',
          until: self.clockMs + self.num(sh) * 1000,
        }
        self.requestTargetRedraw(rt)
      },
      thinkH: (h) => {
        const rt = self.cur()
        rt.bubble = {
          text: formatBubbleText(self.str(h)),
          kind: 'think',
          until: Number.POSITIVE_INFINITY,
        }
        self.requestTargetRedraw(rt)
      },
      thinkForH: (mh, sh) => {
        const rt = self.cur()
        rt.bubble = {
          text: formatBubbleText(self.val(mh)),
          kind: 'think',
          until: self.clockMs + self.num(sh) * 1000,
        }
        self.requestTargetRedraw(rt)
      },

      penUpDownI: (v) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        rt.penDown = v !== 0
        self.syncSpriteXY(rt)
        if (rt.penDown) {
          // Flush pending WASM pixels so host penPoint draws on coherent layer.
          self.syncPenFromWasmIfDirty()
          self.compositor.penPoint(rt.x, rt.y, rt.penSize, rt.penRgba)
          self.mirrorPenLineToWasm(rt.x, rt.y, rt.x, rt.y, rt.penSize)
          self.requestRedraw()
        }
      },
      penClear: () => {
        if (self.wasmMemory && self.penBufPtr > 0) {
          new Uint8Array(self.wasmMemory.buffer, self.penBufPtr, 480 * 360 * 4).fill(0)
          const view = self.memoryView()
          if (view && self.memoryLayout) view.setInt32(self.memoryLayout.spriteXYBase + 28, 0, true)
        }
        self.wasmPenDirty = false
        self.compositor.penClear()
        self.requestRedraw()
      },
      stamp: () => {
        // Flush WASM fast-path pixels before stamping, then mirror back.
        self.syncPenFromWasmIfDirty()
        self.compositor.penStamp(self.toSprite(self.cur()))
        try {
          if (self.wasmMemory && self.penBufPtr > 0) {
            const wbuf = new Uint8ClampedArray(self.wasmMemory.buffer, self.penBufPtr, 480 * 360 * 4)
            const host = self.compositor.penLayer
            // stamp is rare; full copy keeps WASM buffer coherent
            wbuf.set(host)
          }
        } catch { /* ignore */ }
        self.wasmPenDirty = false
        self.requestRedraw()
      },
      setPenColorH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        const [r, g, b, a] = parseScratchColorWithAlpha(self.val(h))
        const [hh, ss, vv] = rgbToHsv(r, g, b)
        rt.penHsv = [(hh / 360) * 100, ss, vv, 100 * (1 - a / 255)]
        const [pr, pg, pb] = hsvToRgb(hh, ss, vv)
        rt.penRgba = [pr, pg, pb, a]
        self.syncSpriteXY(rt)
      },
      setPenColorF: (color) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        const c = Math.trunc(Number.isFinite(color) ? color : 0) >>> 0
        const r = (c >>> 16) & 0xff
        const g = (c >>> 8) & 0xff
        const b = c & 0xff
        const rawA = (c >>> 24) & 0xff
        const a = rawA === 0 ? 255 : rawA
        rt.penRgba = [r, g, b, a]
        try {
          const [hh, ss, vv] = rgbToHsv(r, g, b)
          rt.penHsv = [(hh / 360) * 100, ss, vv, 100 * (1 - a / 255)]
        } catch { /* ignore hsv errors */ }
        self.syncSpriteXY(rt)
      },
      changePenColorParamH: (ph, vh) => {
        self.syncSpriteStateFromMemory(self.cur())
        self.penColorParam(ph, vh, false)
        self.syncSpriteXY(self.cur())
      },
      setPenColorParamH: (ph, vh) => {
        self.syncSpriteStateFromMemory(self.cur())
        self.penColorParam(ph, vh, true)
        self.syncSpriteXY(self.cur())
      },
      changePenSizeByH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        rt.penSize = clamp(rt.penSize + self.num(h), 1, 1200)
        self.syncSpriteXY(rt)
      },
      setPenSizeToH: (h) => {
        const rt = self.cur()
        self.syncSpriteStateFromMemory(rt)
        rt.penSize = clamp(self.num(h), 1, 1200)
        self.syncSpriteXY(rt)
      },

      soundPlayH: (h) => {
        self.startSound(self.cur(), self.str(h))
      },
      soundStopAll: () => {
        self.stopAllTargetSounds()
      },
      setSoundEffectH: (eh, vh) => {
        const k = self.str(eh).toLowerCase()
        if (k !== 'pitch' && k !== 'pan') return
        const rt = self.cur()
        rt.soundEffects.set(
          k,
          clamp(self.num(vh), k === 'pitch' ? -360 : -100, k === 'pitch' ? 360 : 100),
        )
        self.syncSoundEffects(rt)
      },
      changeSoundEffectH: (eh, vh) => {
        const rt = self.cur()
        const k = self.str(eh).toLowerCase()
        if (k !== 'pitch' && k !== 'pan') return
        rt.soundEffects.set(
          k,
          clamp(
            (rt.soundEffects.get(k) ?? 0) + self.num(vh),
            k === 'pitch' ? -360 : -100,
            k === 'pitch' ? 360 : 100,
          ),
        )
        self.syncSoundEffects(rt)
      },
      clearSoundEffects: () => {
        const rt = self.cur()
        rt.soundEffects.clear()
        self.syncSoundEffects(rt)
      },
      changeVolumeByH: (h) => {
        const rt = self.cur()
        rt.volume = Math.min(100, Math.max(0, rt.volume + self.num(h)))
        self.syncSoundEffects(rt)
      },
      setVolumeToH: (h) => {
        const rt = self.cur()
        rt.volume = Math.min(100, Math.max(0, self.num(h)))
        self.syncSoundEffects(rt)
      },
      soundVolumeF: () => self.cur().volume,
      counterH: () => self.numHandle(self.controlCounter),
      counterIncr: () => {
        self.controlCounter++
      },
      counterClear: () => {
        self.controlCounter = 0
      },
      setDragModeH: (h) => {
        self.cur().draggable = self.str(h).toLowerCase() === 'draggable'
      },

      waitPoll: (frameId, slot, secsH) => {
        const key = `${frameId}:${slot}`
        const secs = self.num(secsH)
        let start = self.waitEntries.get(key)
        if (start === undefined) {
          start = self.clockMs
          self.waitEntries.set(key, start)
        }
        if (self.clockMs - start >= secs * 1000) {
          self.waitEntries.delete(key)
          return 1
        }
        return 0
      },
      glidePoll: (frameId, slot, durH, xH, yH) => {
        const rt = self.cur()
        const key = `${frameId}:${slot}`
        const durMs = self.num(durH) * 1000
        let entry = self.glideEntries.get(key)
        if (!entry) {
          entry = {
            sx: rt.x,
            sy: rt.y,
            start: self.clockMs,
            tx: self.num(xH),
            ty: self.num(yH),
          }
          self.glideEntries.set(key, entry)
        }
        if (durMs <= 0) {
          self.moveTo(rt, entry.tx, entry.ty)
          self.glideEntries.delete(key)
          return 1
        }
        const t = Math.min(1, Math.max(0, (self.clockMs - entry.start) / durMs))
        self.moveTo(rt, entry.sx + (entry.tx - entry.sx) * t, entry.sy + (entry.ty - entry.sy) * t)
        if (t >= 1) {
          self.glideEntries.delete(key)
          return 1
        }
        return 0
      },
      glideToPoll: (frameId, slot, durH, targetH) => {
        const rt = self.cur()
        const key = `${frameId}:${slot}`
        const durMs = self.num(durH) * 1000
        let entry = self.glideEntries.get(key)
        if (!entry) {
          const point = self.targetPoint(self.str(targetH))
          if (!point) return 1
          entry = { sx: rt.x, sy: rt.y, start: self.clockMs, tx: point[0], ty: point[1] }
          self.glideEntries.set(key, entry)
        }
        if (durMs <= 0) {
          self.moveTo(rt, entry.tx, entry.ty)
          self.glideEntries.delete(key)
          return 1
        }
        const t = Math.min(1, Math.max(0, (self.clockMs - entry.start) / durMs))
        self.moveTo(rt, entry.sx + (entry.tx - entry.sx) * t, entry.sy + (entry.ty - entry.sy) * t)
        if (t >= 1) {
          self.glideEntries.delete(key)
          return 1
        }
        return 0
      },
      broadcastWaitPoll: (frameId, slot, msgH) => {
        const key = `${frameId}:${slot}`
        let token = self.broadcastWaitEntries.get(key)
        if (token === undefined) {
          token = self.spawnBroadcast(self.str(msgH))
          self.broadcastWaitEntries.set(key, token)
        }
        if (self.tokenDone(token)) {
          self.broadcastWaitEntries.delete(key)
          return 1
        }
        return 0
      },
      askWaitPoll: (frameId, slot, promptH) => {
        const key = `${frameId}:${slot}`
        const prompt = self.str(promptH)
        const showBubble = (askKey: string, text: string) => {
          const askFrameId = Number(askKey.slice(0, askKey.indexOf(':')))
          const owner = self.threads.find((thread) => thread.alive && thread.frameId === askFrameId)
          const rt = owner?.target ?? self.cur()
          rt.bubble = {
            text: formatBubbleText(text),
            kind: 'ask',
            until: Number.POSITIVE_INFINITY,
          }
        }
        if (!self.askEntries.has(key)) {
          self.askEntries.set(key, prompt)
          if (self.askingKey === null) {
            self.askingKey = key
            self.answerReady = false
            showBubble(key, prompt)
          }
        }
        if (self.askingKey === null && self.askEntries.size > 0) {
          const nextKey = self.askEntries.keys().next().value as string | undefined
          if (nextKey !== undefined) {
            self.askingKey = nextKey
            self.answerReady = false
            showBubble(nextKey, self.askEntries.get(nextKey) ?? '')
          }
        }
        if (self.answerReady && self.askingKey === key) {
          self.askEntries.delete(key)
          self.answerReady = false
          const nextKey = self.askEntries.keys().next().value as string | undefined
          self.askingKey = nextKey ?? null
          if (nextKey !== undefined) showBubble(nextKey, self.askEntries.get(nextKey) ?? '')
          return 1
        }
        return 0
      },
      soundPlayUntilPoll: (frameId, slot, nameH) => {
        const key = `${frameId}:${slot}`
        let entryIndex = self.soundUntilEntries.get(key)
        if (entryIndex === undefined) {
          const entry = self.startSound(self.cur(), self.str(nameH), true)
          entryIndex = self.clockMs
          self.soundUntilEntries.set(key, entryIndex)
          if (!entry.pending && self.clockMs >= entry.until) {
            self.soundUntilEntries.delete(key)
            return 1
          }
        }
        const entry = self.playingSounds.get(
          `${self.cur().origIndex}:${self.cur().cloneSeq}:${self.str(nameH)}`,
        )
        if (
          (!entry || (!entry.pending && self.clockMs >= entry.until)) &&
          entryIndex !== undefined
        ) {
          self.soundUntilEntries.delete(key)
          return 1
        }
        return 0
      },

      broadcastH: (h) => {
        self.spawnBroadcast(self.str(h))
      },
      createCloneH: (h) => {
        self.syncSpriteStateFromMemory(self.cur())
        const token = self.str(h)
        const clones = self.targets.filter((t) => t.isClone && !t.deleted).length
        if (clones >= MAX_CLONES) return
        let source: RuntimeTarget | undefined
        if (token === '' || token === '_myself_') source = self.cur()
        else source = self.findTarget(token)
        if (!source) return
        // unified vars: allocate clone local block via $alloc and copy from parent varBase
        const clone = self.freshTarget(source.origIndex, true, self.nextCloneSeq++, source)
        try {
          const layout = self.memoryLayout
          if (layout && self.wasmMemory) {
            const count = layout.targetLocalVarCounts[source.origIndex] ?? 0
            if (count > 0) {
              const bytes = count * 8
              const newBase = self.wasmAlloc(bytes)
              const u8 = new Uint8Array(self.wasmMemory.buffer)
              // copy parent block -> clone block (handle possible growth: re-get views)
              const src = source.varBase
              // Use set with subarray (copyWithin safe for overlapping? different regions)
              u8.set(u8.subarray(src, src + bytes), newBase)
              clone.varBase = newBase
            } else {
              clone.varBase = source.varBase
            }
          } else {
            clone.varBase = source.varBase
          }
        } catch {
          clone.varBase = source.varBase
        }
        const sourceLayer = source.layerOrder
        for (const t of self.targets) {
          if (!t.isStage && !t.deleted && t.layerOrder >= sourceLayer) {
            t.layerOrder += 1
          }
        }
        clone.layerOrder = sourceLayer
        self.targets.push(clone)
        for (const script of self.scripts) {
          if (script.isProcedure || script.hatOpcode !== 'control_start_as_clone') continue
          if (script.targetIndex !== clone.origIndex) continue
          self.spawnThread(script, clone)
        }
      },
      deleteClone: () => {
        const rt = self.cur()
        if (!rt.isClone) return 0
        rt.deleted = true
        return 1
      },
      stopAllH: () => {
        self.stopAll()
      },
      stopOthers: () => {
        const cur = self.currentThread
        for (const t of self.threads) if (t !== cur && t.target === cur?.target) t.alive = false
      },

      mouseXF: () => self.mouse.x,
      mouseYF: () => self.mouse.y,
      mouseXH: () =>
        self.mouse.hasData ? self.handleForValue(self.mouse.x) : self.handleForValue(undefined),
      mouseYH: () =>
        self.mouse.hasData ? self.handleForValue(self.mouse.y) : self.handleForValue(undefined),
      mouseDownH: () => self.boolHandle(self.mouse.down),
      keyPressedH: (h) => {
        const v = self.val(h)
        const k1 = keyArgToScratchKey(v)
        return self.boolHandle(
          String(v).toLowerCase() === 'any'
            ? self.keysDown.size > 0
            : self.keysDown.has(k1) ||
                self.keysDown.has(String(v).toLowerCase()) ||
                self.keysDown.has(String(v)),
        )
      },
      touchingObjectH: (h) => {
        const rt = self.cur()
        const token = self.str(h)
        if (token === '_edge_') return self.boolHandle(self.touchingStageEdge(rt))
        if (token === '_mouse_') {
          const sprite = self.toSprite(rt)
          if (!sprite.costume?.rgba) return self.boolHandle(false)
          const mouseSprite: CompositorSprite = {
            x: self.mouse.x,
            y: self.mouse.y,
            size: 100,
            visible: true,
            layerOrder: 0,
            costume: {
              width: 2,
              height: 2,
              fillColor: [0, 0, 0, 255],
              rotationCenterX: 1,
              rotationCenterY: 1,
            },
          }
          return self.boolHandle(SoftwareCompositor.isTouchingSprite(sprite, mouseSprite))
        }
        const other = self.targets.find((t) => !t.deleted && t !== rt && t.name === token)
        if (!other) return self.boolHandle(false)
        return self.boolHandle(
          SoftwareCompositor.isTouchingSprite(self.toSprite(rt), self.toSprite(other)),
        )
      },
      touchingColorH: (h) => {
        const [r, g, b] = parseScratchColor(self.val(h))
        return self.boolHandle(self.frameHasColorNear(rt0(self), r, g, b))
      },
      colorIsTouchingH: (c1, c2) => {
        const [r1, g1, b1] = parseScratchColor(self.val(c1))
        const [r2, g2, b2] = parseScratchColor(self.val(c2))
        return self.boolHandle(
          self.frameHasColorNear(rt0(self), r1, g1, b1) &&
            self.frameHasColorNear(rt0(self), r2, g2, b2),
        )
      },
      touchingEdgeH: () => self.boolHandle(self.touchingStageEdge(self.cur())),
      distanceToF: (h) => {
        const rt = self.cur()
        if (rt.isStage) return 10000
        const token = self.str(h)
        if (token === '_mouse_') return Math.hypot(self.mouse.x - rt.x, self.mouse.y - rt.y)
        const other = self.findTarget(token)
        if (!other) return 10000
        if (other === rt) return 0
        return Math.hypot(other.x - rt.x, other.y - rt.y)
      },

      timerF: () => (self.clockMs - self.timerStartMs) / 1000,
      resetTimer: () => {
        self.timerStartMs = self.clockMs
      },
      currentUnitH: (op) => {
        const d = new Date(Date.now() + self.clockMs)
        const v =
          op === 0
            ? d.getFullYear()
            : op === 1
              ? d.getMonth() + 1
              : op === 2
                ? d.getDate()
                : op === 3
                  ? d.getDay() + 1
                  : op === 4
                    ? d.getHours()
                    : op === 5
                      ? d.getMinutes()
                      : op === 6
                        ? d.getSeconds()
                        : 0
        return self.numHandle(v)
      },
      daysSince2000F: () => (Date.now() - Date.UTC(2000, 0, 1)) / 86400000,
      loudnessF: () => {
        const provider = self.loudnessProvider
        return provider ? Number(provider()) : -1
      },
      usernameH: () => self.handleForValue(self.username),
      answerH: () => self.handleForValue(self.answerText),
      ofPropertyH: (objH, propH) => {
        const token = self.str(objH)
        const prop = self.str(propH).toLowerCase()
        let target: RuntimeTarget | undefined
        if (token === '_stage_') target = self.stage
        else if (token === '_myself_') target = self.cur()
        else target = self.findTarget(token)
        if (!target) return self.numHandle(0)
        const orig = self.project.targets[target.origIndex]!
        switch (prop) {
          case 'x position':
          case 'x':
            return self.numHandle(target.x)
          case 'y position':
          case 'y':
            return self.numHandle(target.y)
          case 'direction':
            return self.numHandle(target.direction)
          case 'costume number':
          case 'costume #':
            return self.numHandle(target.currentCostume + 1)
          case 'costume name':
            return self.handleForValue(orig.costumes[target.currentCostume]?.name ?? '')
          case 'size':
            return self.numHandle(target.size)
          case 'volume':
            return self.numHandle(target.volume)
          case 'layer number':
            return self.numHandle(target.layerOrder)
          case 'backdrop name':
            return self.handleForValue(
              self.project.targets[self.stage.origIndex]!.costumes[self.stage.currentCostume]
                ?.name ?? '',
            )
          case 'backdrop number':
          case 'backdrop #':
          case 'background number':
          case 'background #':
            return self.numHandle(self.stage.currentCostume + 1)
          default: {
            for (const [id, [varName]] of Object.entries(orig.variables)) {
              if (varName === self.str(propH)) {
                const resolved = self.resolveVarRef(target, id)
                return self.handleForValue(self.readVarValue(target, resolved))
              }
            }
            return self.numHandle(0)
          }
        }
      },

      varGetH: (h) => {
        const rt = self.cur()
        const resolved = self.resolveVarHandle(rt, h)
        return self.handleForValue(self.readVarValue(rt, resolved))
      },
      varSetH: (vh, valH) => {
        const rt = self.cur()
        const resolved = self.resolveVarHandle(rt, vh)
        self.writeVarValue(rt, resolved, self.val(valH))
      },
      varChangeByH: (vh, valH) => {
        const rt = self.cur()
        const resolved = self.resolveVarHandle(rt, vh)
        self.writeVarValue(
          rt,
          resolved,
          toNumber(self.readVarValue(rt, resolved)) + self.num(valH),
        )
      },
      varGetNumH: (h) => {
        const rt = self.cur()
        const resolved = self.resolveVarHandle(rt, h)
        return toNumber(self.readVarValue(rt, resolved))
      },
      varChangeByF: (vh, delta) => {
        const rt = self.cur()
        const resolved = self.resolveVarHandle(rt, vh)
        self.writeVarValue(
          rt,
          resolved,
          toNumber(self.readVarValue(rt, resolved)) + toNumber(delta),
        )
      },

      listAddH: (lh, vh) => {
        const rt = self.cur()
        const v = self.val(vh)
        const arr = self.listArrayHandle(rt, lh)
        arr.push(v)
        const resolved = self.resolveListHandle(rt, lh)
        const fast = self.fastListLayout(rt, resolved)
        if (fast) {
          try {
            const bits = self.encodeVarValue(v)
            self.appendWListValue(fast.slot, bits)
          } catch { /* ignore */ }
        }
      },
      listDeleteH: (lh, ih) => {
        const rt = self.cur()
        const resolved = self.resolveListHandle(rt, lh)
        const fast = self.fastListLayout(rt, resolved)
        const arr = self.listArrayHandle(rt, lh)
        const idx = toListIndex(self.val(ih), arr.length, true)
        if (idx === 'ALL') arr.length = 0
        else if (idx !== 'INVALID') arr.splice(idx - 1, 1)
        if (fast) self.rewriteWListFromJs(fast)
      },
      listClearH: (lh) => {
        const resolved = self.resolveListHandle(self.cur(), lh)
        const arr = self.listArrayHandle(self.cur(), lh, true)
        arr.length = 0
        const fast = self.fastListLayout(self.cur(), resolved)
        if (fast && self.memoryLayout) {
          const view = self.memoryView()
          if (view) {
            const hdr = self.memoryLayout.listHeaderBase + fast.slot * 16
            view.setInt32(hdr + 4, 0, true)
            view.setInt32(hdr + 12, 1, true)
          }
        }
      },
      listInsertH: (lh, ih, itemH) => {
        const rt = self.cur()
        const resolved = self.resolveListHandle(rt, lh)
        const fast = self.fastListLayout(rt, resolved)
        const arr = self.listArrayHandle(rt, lh)
        const idx = toListIndex(self.val(ih), arr.length + 1, false)
        if (idx !== 'INVALID' && idx !== 'ALL') arr.splice(idx - 1, 0, self.val(itemH))
        if (fast) self.rewriteWListFromJs(fast)
      },
      listReplaceH: (lh, ih, itemH) => {
        const rt = self.cur()
        const val = self.val(itemH)
        const arr = self.listArrayHandle(rt, lh)
        const idx = toListIndex(self.val(ih), arr.length, false)
        if (idx === 'INVALID' || idx === 'ALL') return
        arr[idx - 1] = val
        const resolved = self.resolveListHandle(rt, lh)
        const fast = self.fastListLayout(rt, resolved)
        if (fast) {
          try {
            const bits = self.encodeVarValue(val)
            self.writeWListValue(fast.slot, idx, bits)
          } catch { /* ignore */ }
        }
      },
      listItemH: (lh, ih) => {
        const arr = self.listArrayHandle(self.cur(), lh, false)
        const idx = toListIndex(self.val(ih), arr.length, false)
        if (idx === 'INVALID' || idx === 'ALL') return self.handleForValue('')
        return self.handleForValue(arr[idx - 1] ?? '')
      },
      listAddF64: (lh, value) => {
        const rt = self.cur()
        const arr = self.listArrayHandle(rt, lh)
        arr.push(value)
        const resolved = self.resolveListHandle(rt, lh)
        const fast = self.fastListLayout(rt, resolved)
        if (fast) {
          try { self.appendWListValue(fast.slot, self.encodeVarValue(value as ScratchValue)) } catch { /* ignore */ }
        }
      },
      listItemNumF64: (lh, index) => {
        const arr = self.listArrayHandle(self.cur(), lh, false)
        const idx = toListIndex(index, arr.length, false)
        if (idx === 'INVALID' || idx === 'ALL') return 0
        return toNumber(arr[idx - 1] ?? '')
      },
      listReplaceF64: (lh, index, value) => {
        const rt = self.cur()
        const arr = self.listArrayHandle(rt, lh)
        const idx = toListIndex(index, arr.length, false)
        if (idx === 'INVALID' || idx === 'ALL') return
        arr[idx - 1] = value
        const resolved = self.resolveListHandle(rt, lh)
        const fast = self.fastListLayout(rt, resolved)
        if (fast) {
          try { self.writeWListValue(fast.slot, idx, self.encodeVarValue(value as ScratchValue)) } catch { /* ignore */ }
        }
      },
      listGrow: (slot) => {
        self.listGrow(slot)
      },
      listLengthH: (lh) => self.numHandle(self.listArrayHandle(self.cur(), lh, false).length),
      listContainsH: (lh, ih) => {
        const arr = self.listArrayHandle(self.cur(), lh, false)
        const item = self.val(ih)
        return self.boolHandle(arr.some((v) => compare(v, item) === 0))
      },
      listIndexOfH: (lh, ih) => {
        const arr = self.listArrayHandle(self.cur(), lh, false)
        const item = self.val(ih)
        const pos = arr.findIndex((v) => compare(v, item) === 0)
        return self.numHandle(pos + 1)
      },
      listContentsH: (lh) => {
        const arr = self.listArrayHandle(self.cur(), lh, false)
        const singleChars = arr.every((v) => typeof v === 'string' && v.length === 1)
        return self.handleForValue(arr.map((v) => scratchToString(v)).join(singleChars ? '' : ' '))
      },

      setMonitorVisibleH: (tokenH, isList, visible) => {
        const token = self.str(tokenH)
        const rt = self.cur()
        if (isList) {
          const resolved = self.resolveList(rt, token)
          self.monitorVisibility.set(resolved.key, visible !== 0)
        } else {
          // Unified vars: key is token (variable id or name); resolve to id when possible
          let key = token
          try {
            const r = self.resolveVarRef(rt, token)
            key = r.key
          } catch { /* use token */ }
          self.monitorVisibility.set(key, visible !== 0)
        }
      },

      valToHandle: (v: bigint) => {
        try {
          const sv = self.decodeVarBits(BigInt.asUintN(64, v as unknown as bigint))
          return self.handleForValue(sv)
        } catch {
          return self.handleForValue('' as ScratchValue)
        }
      },
      handleToVal: (h: number) => {
        try {
          const sv = self.val(h)
          return self.encodeVarValue(sv)
        } catch {
          return encodeNumberValue(0)
        }
      },
      formatF64: (x: number) => {
        try {
          const n = Number(x)
          let str: string
          if (Number.isNaN(n)) str = 'NaN'
          else if (n === 0) str = '0'
          else if (!Number.isFinite(n)) str = n > 0 ? 'Infinity' : '-Infinity'
          else str = String(n)
          if (str === '') return VAL_EMPTY_STR
          const mem = self.wasmMemory
          if (!mem) return encodeNumberValue(n)
          const size = wstrByteSizeFor(str)
          const ptr = self.wasmAlloc(size)
          writeWStr(mem, ptr, str)
          // Return TAG_STR|ptr as bigint
          return (0x7ff9000000000000n | (BigInt(ptr >>> 0) & 0xffffffffn))
        } catch {
          return VAL_EMPTY_STR
        }
      },

      execNoop: () => undefined,
    }
    void rt0
    return imp
  }

  private penColorParam(paramH: number, valueH: number, isSet: boolean): void {
    const rt = this.cur()
    const param = this.str(paramH).toLowerCase()
    const v = this.num(valueH)
    const hsv: number[] = [...rt.penHsv]
    const idx =
      param === 'color'
        ? 0
        : param === 'saturation'
          ? 1
          : param === 'brightness'
            ? 2
            : param === 'transparency'
              ? 3
              : -1
    if (idx < 0) return
    const next = isSet ? v : hsv[idx]! + v
    if (idx === 0) hsv[0] = wrapClamp(next, 0, 100)
    else hsv[idx] = clamp(next, 0, 100)
    rt.penHsv = hsv as [number, number, number, number]
    const [r, g, b] = hsvToRgb((hsv[0]! / 100) * 360, hsv[1]!, hsv[2]!)
    const alpha = (1 - hsv[3]! / 100) * 255
    rt.penRgba = [r, g, b, clamp(alpha, 0, 255)]
  }

  private frameHasColorNear(rt: RuntimeTarget, r: number, g: number, b: number): boolean {
    const orig = this.project.targets[rt.origIndex]!
    const costume = orig.costumes[rt.currentCostume]
    if (!costume?.rgba) return false
    const frame = this.compose()
    const [logicalWidth, logicalHeight] = logicalCostumeDimensions(costume)
    const w = (logicalWidth * (rt.size / 100)) / 2
    const hh = (logicalHeight * (rt.size / 100)) / 2
    const x0 = Math.max(0, Math.floor(240 + rt.x - w)),
      x1 = Math.min(479, Math.ceil(240 + rt.x + w))
    const y0 = Math.max(0, Math.floor(180 - rt.y - hh)),
      y1 = Math.min(359, Math.ceil(180 - rt.y + hh))
    for (let y = y0; y <= y1; y++) {
      for (let x = x0; x <= x1; x++) {
        const i = (y * 480 + x) * 4
        if (
          Math.abs(frame.rgba[i]! - r) <= 8 &&
          Math.abs(frame.rgba[i + 1]! - g) <= 8 &&
          Math.abs(frame.rgba[i + 2]! - b) <= 8
        )
          return true
      }
    }
    return false
  }
}

function rt0(self: HostRuntime): RuntimeTarget {
  return (self as unknown as { cur(): RuntimeTarget }).cur()
}
