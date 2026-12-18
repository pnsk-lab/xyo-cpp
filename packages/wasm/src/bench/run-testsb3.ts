import { resolve } from 'node:path'
import { pathToFileURL } from 'node:url'
import { compileSb3, instantiate, CompileError } from '../index'
import type { HostRuntime } from '../runtime/host'
import type { ScratchWasmRuntime } from '../runtime/instance'
import type { Sb3Project } from '../sb3/types'
import { createAssert } from '../../../testsb3/harness/assert.ts'

const testsb3Root = resolve(import.meta.dir, '../../../testsb3')
const filterArg = process.argv.slice(2).join(' ').trim() || undefined

type ScratchValue = string | number | boolean | null | undefined

interface ScratchTestCaseLike {
  id: string
  description: string
  specSection: string
  features: string[]
  project: Record<string, unknown>
  steps?: number
  autoGreenFlag?: boolean
  setup?: (rt: unknown) => void | Promise<void>
  run?: (rt: unknown) => void | Promise<void>
  verify: (rt: unknown, assert: ReturnType<typeof createAssert>) => void | Promise<void>
}

interface RuntimeTargetInternal {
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

interface CompiledScriptInternal {
  index: number
  targetIndex: number
  hatOpcode: string
  isProcedure: boolean
}

interface ThreadInternal {
  alive: boolean
  scriptIndex: number
  target: RuntimeTargetInternal
}

interface HostInternals {
  project: Sb3Project
  scripts: CompiledScriptInternal[]
  targets: RuntimeTargetInternal[]
  stage: RuntimeTargetInternal
  threads: ThreadInternal[]
  mouse: { x: number; y: number; down: boolean }
  askEntries: Map<string, string>
  askingKey: string | null
  compositor: {
    penPoint: (...args: unknown[]) => void
    penLine: (...args: unknown[]) => void
    penClear: () => void
    penStamp: (...args: unknown[]) => void
  }
  handleForValue: (value: ScratchValue) => number
  spawnThread: (script: CompiledScriptInternal, target: RuntimeTargetInternal) => unknown
}

function internals(host: HostRuntime): HostInternals {
  return host as unknown as HostInternals
}

const GRAPHIC_EFFECT_NAMES = [
  'color',
  'fisheye',
  'whirl',
  'pixelate',
  'mosaic',
  'brightness',
  'ghost',
]

function finiteOr(value: unknown, fallback: number): number {
  const n = Number(value)
  return Number.isFinite(n) ? n : fallback
}

function canvasToScratchX(data: Record<string, unknown>): number {
  const x = finiteOr(data.x, 0)
  const width = finiteOr(data.canvasWidth, 480) || 480
  return Math.max(-240, Math.min(240, (x / width) * 480 - 240))
}

function canvasToScratchY(data: Record<string, unknown>): number {
  const y = finiteOr(data.y, 0)
  const height = finiteOr(data.canvasHeight, 360) || 360
  return Math.max(-180, Math.min(180, 180 - (y / height) * 360))
}

class TargetFacade {
  readonly customState = new Map<string, Record<string, unknown>>()
  readonly sprite: Record<string, unknown>

  constructor(
    private readonly bridge: RuntimeBridge,
    readonly origIndex: number,
    readonly cloneSeq: number,
    readonly isClone: boolean,
  ) {
    this.sprite = bridge.spriteStateFor(origIndex)
  }

  current(): RuntimeTargetInternal | undefined {
    const targets = internals(this.bridge.runtime.host).targets
    if (this.isClone) {
      return targets.find(
        (t) => t.isClone && t.origIndex === this.origIndex && t.cloneSeq === this.cloneSeq,
      )
    }
    return targets.find((t) => !t.isClone && t.origIndex === this.origIndex)
  }

  private original() {
    return internals(this.bridge.runtime.host).project.targets[this.origIndex]
  }

  get id(): string {
    return this.isClone ? `${this.origIndex}:clone:${this.cloneSeq}` : `${this.origIndex}`
  }

  get name(): string {
    return this.original()?.name ?? ''
  }

  get isStage(): boolean {
    return Boolean(this.original()?.isStage)
  }

  get isOriginal(): boolean {
    return !this.isClone
  }

  get x(): number {
    return this.current()?.x ?? 0
  }
  set x(value: number) {
    const target = this.current()
    if (target) target.x = finiteOr(value, 0)
  }

  get y(): number {
    return this.current()?.y ?? 0
  }
  set y(value: number) {
    const target = this.current()
    if (target) target.y = finiteOr(value, 0)
  }

  get direction(): number {
    return this.current()?.direction ?? 90
  }
  set direction(value: number) {
    const target = this.current()
    if (target) target.direction = finiteOr(value, 90)
  }

  get size(): number {
    return this.current()?.size ?? 100
  }
  set size(value: number) {
    const target = this.current()
    if (target) target.size = finiteOr(value, 100)
  }

  get visible(): boolean {
    return this.current()?.visible ?? true
  }
  set visible(value: boolean) {
    const target = this.current()
    if (target) target.visible = Boolean(value)
  }

  get currentCostume(): number {
    return this.current()?.currentCostume ?? 0
  }
  set currentCostume(value: number) {
    const target = this.current()
    if (target) target.currentCostume = Math.max(0, Math.trunc(finiteOr(value, 0)))
  }

  get rotationStyle(): string {
    return this.current()?.rotationStyle ?? 'all around'
  }
  set rotationStyle(value: string) {
    const target = this.current()
    if (target) target.rotationStyle = String(value)
  }

  get volume(): number {
    return this.current()?.volume ?? 100
  }
  set volume(value: number) {
    const target = this.current()
    if (target) target.volume = finiteOr(value, 100)
  }

  get layerOrder(): number {
    return this.current()?.layerOrder ?? 0
  }

  get draggable(): boolean {
    return (
      this.current()?.draggable ??
      this.bridge.draggableState.get(this.key()) ??
      Boolean(this.original()?.draggable)
    )
  }
  set draggable(value: boolean) {
    this.bridge.draggableState.set(this.key(), Boolean(value))
  }

  private key(): string {
    return this.isClone ? `c:${this.origIndex}:${this.cloneSeq}` : `o:${this.origIndex}`
  }

  get effects(): Record<string, number> {
    const result: Record<string, number> = Object.fromEntries(
      GRAPHIC_EFFECT_NAMES.map((name) => [name, 0]),
    )
    for (const [name, value] of this.current()?.effects ?? []) result[name] = value
    return result
  }
  set effects(value: Record<string, number>) {
    const target = this.current()
    if (!target) return
    target.effects.clear()
    for (const [name, effectValue] of Object.entries(value))
      target.effects.set(name, finiteOr(effectValue, 0))
  }

  get soundEffects(): { pitch: number; pan: number } & Record<string, number> {
    const result: { pitch: number; pan: number } & Record<string, number> = { pitch: 0, pan: 0 }
    for (const [name, value] of this.current()?.soundEffects ?? []) result[name] = value
    return result
  }
  set soundEffects(value: Record<string, number>) {
    const target = this.current()
    if (!target) return
    target.soundEffects.clear()
    for (const [name, effectValue] of Object.entries(value))
      target.soundEffects.set(name, finiteOr(effectValue, 0))
  }

  private variableObject(owner: TargetFacade, key: string, name: string, type: '' | 'list') {
    return {
      id: key,
      name,
      type,
      isCloud: false,
      get value() {
        const target = owner.current()
        if (!target) return type === 'list' ? [] : ''
        if (type === 'list') {
          try {
            const host = (owner as unknown as { bridge: { runtime: { host: { getListByName: (n: string, s?: string) => unknown[] } } } }).bridge.runtime.host
            let v = host.getListByName(name, owner.name) as unknown[] | undefined
            if (v === undefined) v = host.getListByName(key, owner.name) as unknown[] | undefined
            if (v === undefined) v = host.getListByName(name) as unknown[] | undefined
            if (Array.isArray(v)) return [...v]
          } catch { /* fallback */ }
          return target.lists.get(key) ?? []
        }
        // Unified vars: read via host
        try {
          const host = (owner as unknown as { bridge: { runtime: { host: { getVarByName: (n: string, s?: string) => unknown } } } }).bridge.runtime.host
          // Try by id first, then by name
          let v = host.getVarByName(key, owner.name)
          if (v === undefined) v = host.getVarByName(name, owner.name)
          if (v === undefined) v = host.getVarByName(key)
          if (v === undefined) v = host.getVarByName(name)
          return v
        } catch {
          return ''
        }
      },
      set value(value: unknown) {
        const target = owner.current()
        if (!target) return
        if (type === 'list') target.lists.set(key, Array.isArray(value) ? [...value] : [])
        else {
          try {
            const host = (owner as unknown as { bridge: { runtime: { host: { setVarByName: (n: string, v: unknown, s?: string) => void } } } }).bridge.runtime.host
            // Prefer id, fallback to name
            host.setVarByName(key, value as never, owner.name)
          } catch { /* ignore */ }
        }
      },
    }
  }

  private ownVariables(type: '' | 'list') {
    const result: Record<string, ReturnType<TargetFacade['variableObject']>> = {}
    const original = this.original()
    const source = type === 'list' ? original?.lists : original?.variables
    for (const [id, tuple] of Object.entries(source ?? {})) {
      result[id] = this.variableObject(this, id, String(tuple[0]), type)
    }
    return result
  }

  get variables() {
    return this.ownVariables('')
  }

  get lists() {
    return this.ownVariables('list')
  }

  lookupVariableByNameAndType(name: string, type: string) {
    const wantedType = type === 'list' ? 'list' : ''
    const findOn = (facade: TargetFacade) => {
      const original = facade.original()
      const source = wantedType === 'list' ? original?.lists : original?.variables
      for (const [id, tuple] of Object.entries(source ?? {})) {
        if (String(tuple[0]) === name) return facade.variableObject(facade, id, name, wantedType)
      }
      return undefined
    }
    const own = findOn(this)
    if (own) return own
    if (!this.isStage) return findOn(this.bridge.stageFacade())
    return undefined
  }

  getCostumes(): Array<Record<string, unknown>> {
    return (this.original()?.costumes ?? []) as unknown as Array<Record<string, unknown>>
  }

  getCurrentCostume(): Record<string, unknown> | undefined {
    return this.getCostumes()[this.currentCostume]
  }

  getLayerOrder(): number {
    return this.layerOrder
  }

  setBubble(kind: string, text: string): void {
    const target = this.current()
    if (!target) return
    target.bubble = { text, kind, until: Number.POSITIVE_INFINITY }
    this.customState.set('Scratch.looks', { ...this.looksState(), text, type: kind })
  }

  private looksState(): Record<string, unknown> {
    const prior = this.customState.get('Scratch.looks') ?? {}
    const target = this.current()
    const bubble = target?.bubble ?? null
    const expired = bubble !== null && this.bridge.runtime.host.clockMs >= bubble.until
    const text = bubble && !expired ? bubble.text : ''
    const type = bubble?.kind ?? prior.type ?? 'say'
    const state = {
      drawableId: text && target?.visible !== false ? 1 : null,
      skinId: text && target?.visible !== false ? 1 : null,
      text,
      type,
      usageId: text ? 'usage-1' : null,
      onSpriteRight: true,
    }
    this.customState.set('Scratch.looks', state)
    return { ...state }
  }

  private soundState(): Record<string, unknown> {
    return { effects: this.soundEffects }
  }

  private penState(): Record<string, unknown> {
    const target = this.current()
    const hsv = target?.penHsv ?? [0, 100, 100, 0]
    const rgba = target?.penRgba ?? [0, 0, 255, 255]
    return {
      penDown: target?.penDown ?? false,
      color: hsv[0],
      saturation: hsv[1],
      brightness: hsv[2],
      transparency: hsv[3],
      penAttributes: {
        diameter: target?.penSize ?? 1,
        color4f: [rgba[0] / 255, rgba[1] / 255, rgba[2] / 255, rgba[3] / 255],
      },
    }
  }

  getCustomState(key: string): Record<string, unknown> | undefined {
    if (key === 'Scratch.looks') return this.looksState()
    if (key === 'Scratch.sound') return this.soundState()
    if (key === 'Scratch.pen') return this.penState()
    const state = this.customState.get(key)
    return state ? { ...state } : undefined
  }

  setCustomState(key: string, value: Record<string, unknown>): void {
    this.customState.set(key, { ...value })
    const target = this.current()
    if (!target) return
    if (key === 'Scratch.sound' && value.effects && typeof value.effects === 'object') {
      this.soundEffects = value.effects as Record<string, number>
    } else if (key === 'Scratch.pen') {
      if (typeof value.penDown === 'boolean') target.penDown = value.penDown
      if (typeof value.penAttributes === 'object' && value.penAttributes !== null) {
        const attrs = value.penAttributes as Record<string, unknown>
        if (typeof attrs.diameter === 'number') target.penSize = attrs.diameter
      }
    }
  }
}

class VmRuntimeFacade {
  readonly listeners = new Map<string, Set<(...args: unknown[]) => void>>()
  readonly ioDevices: Record<string, { postData: (data: Record<string, unknown>) => void }>
  audioEngine: { getLoudness?: () => number } | undefined = { getLoudness: () => 0 }

  constructor(private readonly bridge: RuntimeBridge) {
    this.ioDevices = {
      keyboard: {
        postData: (data) => {
          this.bridge.runtime.postKey(String(data.key ?? ''), Boolean(data.isDown))
        },
      },
      mouse: {
        postData: (data) => {
          const host = internals(this.bridge.runtime.host)
          this.bridge.runtime.postMouse(
            canvasToScratchX(data),
            canvasToScratchY(data),
            Boolean(data.isDown ?? host.mouse.down),
          )
        },
      },
    }
  }

  get redrawRequested(): boolean {
    return this.bridge.runtime.host.redrawRequested
  }

  set redrawRequested(value: boolean) {
    this.bridge.runtime.host.redrawRequested = value
  }

  get renderer() {
    return this.bridge.rendererFacade
  }

  get targets(): TargetFacade[] {
    return this.bridge.targetFacades()
  }

  get threads(): unknown[] {
    return internals(this.bridge.runtime.host).threads
  }

  startHats(
    requestedHatOpcode: string,
    _optMatchFields?: Record<string, unknown> | null,
    optTarget?: TargetFacade,
  ): unknown[] {
    if (
      requestedHatOpcode !== 'event_whenthisspriteclicked' &&
      requestedHatOpcode !== 'event_whenstageclicked'
    ) {
      return []
    }
    const host = internals(this.bridge.runtime.host)
    const targets = optTarget ? [optTarget.current()] : host.targets

    const started: unknown[] = []
    for (const target of targets) {
      if (!target || target.deleted) continue
      for (const script of host.scripts) {
        if (script.isProcedure || script.hatOpcode !== requestedHatOpcode) continue
        if (script.targetIndex !== target.origIndex) continue
        for (const thread of host.threads) {
          if (thread.alive && thread.target === target && thread.scriptIndex === script.index) {
            thread.alive = false
          }
        }
        started.push(host.spawnThread(script, target))
      }
    }
    return started
  }

  getTargetForStage(): TargetFacade {
    return this.bridge.stageFacade()
  }

  getSpriteTargetByName(name: string): TargetFacade | undefined {
    return (
      this.targets.find((target) => target.name === name && !target.isStage && target.isOriginal) ??
      this.targets.find((target) => target.name === name && !target.isStage)
    )
  }

  get _cloneCounter(): number {
    return internals(this.bridge.runtime.host).targets.filter(
      (target) => target.isClone && !target.deleted,
    ).length
  }

  clonesAvailable(): boolean {
    return this._cloneCounter < 300
  }

  getMonitorState(): { get: (id: string) => { get: (key: string) => unknown } | undefined } {
    return {
      get: (id: string) => {
        const visible = this.bridge.runtime.host.monitorVisible(id)
        if (visible === undefined) return undefined
        return { get: (key: string) => (key === 'visible' ? visible : undefined) }
      },
    }
  }

  get monitorBlocks(): {
    getBlock: (id: string) => { isMonitored: boolean } | undefined
    _blocks: Record<string, { isMonitored: boolean }>
  } {
    const blocks: Record<string, { isMonitored: boolean }> = {}
    for (const monitor of internals(this.bridge.runtime.host).project.monitors) {
      const visible = this.bridge.runtime.host.monitorVisible(monitor.id)
      if (visible !== undefined) blocks[monitor.id] = { isMonitored: visible }
    }
    return {
      getBlock: (id: string) => blocks[id],
      _blocks: blocks,
    }
  }

  requestRedraw(): void {
    this.bridge.runtime.host.redrawRequested = true
  }

  on(event: string, listener: (...args: unknown[]) => void): this {
    let listeners = this.listeners.get(event)
    if (!listeners) {
      listeners = new Set()
      this.listeners.set(event, listeners)
    }
    listeners.add(listener)
    return this
  }

  emit(event: string, ...args: unknown[]): boolean {
    if (event === 'ANSWER') {
      this.bridge.runtime.postAnswer(String(args[0] ?? ''))
    } else if (event === 'SAY') {
      const [target, kind, text] = args
      if (target instanceof TargetFacade)
        target.setBubble(String(kind ?? 'say'), String(text ?? ''))
    } else if (event === 'STOP_FOR_TARGET') {
      const target = args[0]
      if (target instanceof TargetFacade) {
        this.bridge.runtime.host.stopWaitingSoundsForTarget(target.origIndex, target.cloneSeq)
      }
    }
    for (const listener of this.listeners.get(event) ?? []) listener(...args)
    return (this.listeners.get(event)?.size ?? 0) > 0
  }

  stopAll(): void {
    this.bridge.outerStopAll()
  }
}

class RuntimeBridge {
  readonly draggableState = new Map<string, boolean>()
  readonly spriteStates = new Map<number, Record<string, unknown>>()
  private readonly facades = new Map<string, TargetFacade>()
  readonly runtimeFacade: VmRuntimeFacade
  readonly rendererFacade: Record<string, unknown>
  private usernameValue = ''
  private seenAskKeys = new Set<string>()

  get username(): string {
    return this.usernameValue
  }

  set username(value: string) {
    this.usernameValue = value
    this.runtime.host.username = value
  }

  constructor(readonly runtime: ScratchWasmRuntime) {
    const host = internals(runtime.host)
    const originalPenPoint = host.compositor.penPoint.bind(host.compositor)
    const originalPenLine = host.compositor.penLine.bind(host.compositor)
    const originalPenClear = host.compositor.penClear.bind(host.compositor)
    const originalPenStamp = host.compositor.penStamp.bind(host.compositor)

    this.runtimeFacade = new VmRuntimeFacade(this)
    runtime.host.redrawListener = () => this.runtimeFacade.requestRedraw()
    this.rendererFacade = {
      draw: () => {
        this.runtimeFacade.redrawRequested = false
      },
      penPoint: (...args: unknown[]) => {
        originalPenPoint(...args)
        this.runtimeFacade.requestRedraw()
      },
      penLine: (...args: unknown[]) => {
        originalPenLine(...args)
        this.runtimeFacade.requestRedraw()
      },
      penClear: () => {
        originalPenClear()
        this.runtimeFacade.requestRedraw()
      },
      penStamp: (...args: unknown[]) => {
        originalPenStamp(...args)
        this.runtimeFacade.requestRedraw()
      },
    }

    host.compositor.penPoint = (...args: unknown[]) => {
      ;(this.rendererFacade.penPoint as (...a: unknown[]) => void)(...args)
    }
    host.compositor.penLine = (...args: unknown[]) => {
      ;(this.rendererFacade.penLine as (...a: unknown[]) => void)(...args)
    }
    host.compositor.penClear = () => {
      ;(this.rendererFacade.penClear as () => void)()
    }
    host.compositor.penStamp = (...args: unknown[]) => {
      ;(this.rendererFacade.penStamp as (...a: unknown[]) => void)(...args)
    }

    runtime.host.soundHooks = {
      playSound: (targetRef, selector) => this.playSoundThroughBank(targetRef, selector),
      stopSound: (targetRef, selector) => {
        const facade = this.facadeForTargetRef(targetRef)
        if (!facade) return
        const resolved = this.resolveSoundForSelector(facade, selector)
        const bank = facade.sprite.soundBank as
          | { stop?: (target: TargetFacade, soundId: string) => void }
          | null
          | undefined
        if (resolved) bank?.stop?.(facade, resolved.soundId)
      },
      stopAllSounds: (targetRef) => {
        const facade = this.facadeForTargetRef(targetRef)
        const bank = facade?.sprite.soundBank as
          | { stopAllSounds?: (target: TargetFacade) => void }
          | undefined
        if (facade) bank?.stopAllSounds?.(facade)
      },
      syncEffects: (targetRef) => {
        const facade = this.facadeForTargetRef(targetRef)
        const bank = facade?.sprite.soundBank as
          | { setEffects?: (target: TargetFacade) => void }
          | undefined
        if (facade) bank?.setEffects?.(facade)
      },
    }
    runtime.host.loudnessProvider = () => {
      const getLoudness = this.runtimeFacade.audioEngine?.getLoudness
      return typeof getLoudness === 'function' ? Number(getLoudness()) : -1
    }
  }

  private facadeForTargetRef(targetRef: {
    origIndex: number
    cloneSeq: number
  }): TargetFacade | undefined {
    return this.targetFacades().find(
      (facade) =>
        facade.origIndex === targetRef.origIndex &&
        (targetRef.cloneSeq === 0 ? !facade.isClone : facade.cloneSeq === targetRef.cloneSeq),
    )
  }

  private resolveSoundForSelector(
    facade: TargetFacade,
    selector: string,
  ): { sound: Record<string, unknown>; soundId: string } | null {
    const sounds = Array.isArray(facade.sprite.sounds)
      ? (facade.sprite.sounds as Array<Record<string, unknown>>)
      : []
    if (sounds.length === 0) return null
    let index = sounds.findIndex((sound) => String(sound.name ?? '') === selector)
    if (index < 0) {
      const parsed = parseInt(selector, 10)
      if (!Number.isNaN(parsed))
        index = (((parsed - 1) % sounds.length) + sounds.length) % sounds.length
    }
    if (index < 0 || index >= sounds.length) return null
    const sound = sounds[index]!
    return {
      sound,
      soundId: String(sound.soundId ?? sound.assetId ?? sound.name ?? ''),
    }
  }

  private playSoundThroughBank(
    targetRef: { origIndex: number; cloneSeq: number },
    selector: string,
  ): { promise?: PromiseLike<unknown>; durationMs?: number } | null {
    const facade = this.facadeForTargetRef(targetRef)
    if (!facade) return null
    const resolved = this.resolveSoundForSelector(facade, selector)
    if (!resolved) return null
    const { sound, soundId } = resolved
    const bank = facade.sprite.soundBank as
      | { playSound?: (target: TargetFacade, soundId: string) => PromiseLike<unknown> }
      | null
      | undefined
    if (!bank?.playSound) return null
    const promise = bank.playSound(facade, soundId)
    const rate = finiteOr(sound.rate, 0)
    const sampleCount = finiteOr(sound.sampleCount, 0)
    return {
      promise: promise && typeof promise.then === 'function' ? promise : undefined,
      durationMs: rate > 0 && sampleCount > 0 ? (sampleCount / rate) * 1000 : 250,
    }
  }

  spriteStateFor(origIndex: number): Record<string, unknown> {
    let state = this.spriteStates.get(origIndex)
    if (!state) {
      const original = internals(this.runtime.host).project.targets[origIndex]
      state = {
        name: original?.name ?? '',
        sounds: (original?.sounds ?? []).map((sound) => ({ ...sound })),
        costumes: (original?.costumes ?? []).map((costume) => ({ ...costume })),
        soundBank: undefined,
      }
      this.spriteStates.set(origIndex, state)
    }
    return state
  }

  targetFacades(): TargetFacade[] {
    const result: TargetFacade[] = []
    for (const target of internals(this.runtime.host).targets) {
      if (target.deleted) continue
      const key = target.isClone
        ? `c:${target.origIndex}:${target.cloneSeq}`
        : `o:${target.origIndex}`
      let facade = this.facades.get(key)
      if (!facade) {
        facade = new TargetFacade(this, target.origIndex, target.cloneSeq, target.isClone)
        this.facades.set(key, facade)
      }
      result.push(facade)
    }
    return result
  }

  stageFacade(): TargetFacade {
    const stage = internals(this.runtime.host).stage
    const key = `o:${stage.origIndex}`
    let facade = this.facades.get(key)
    if (!facade) {
      facade = new TargetFacade(this, stage.origIndex, 0, false)
      this.facades.set(key, facade)
    }
    return facade
  }

  afterStep(): void {
    const host = internals(this.runtime.host)
    if (
      host.askingKey &&
      host.askEntries.has(host.askingKey) &&
      !this.seenAskKeys.has(host.askingKey)
    ) {
      this.seenAskKeys.add(host.askingKey)
      this.runtimeFacade.emit('QUESTION', host.askEntries.get(host.askingKey))
    }
    if (!host.askingKey) this.seenAskKeys.clear()
  }

  outerStopAll(): void {
    this.runtime.stopAll()
  }
}

class Scratch2WasmHeadlessRuntime {
  vm!: Record<string, unknown> & {
    runtime: VmRuntimeFacade
    postIOData: (device: string, data: Record<string, unknown>) => void
    setTurboMode: (on: boolean) => void
    stopAll: () => void
  }
  renderer!: Record<string, unknown>
  audioEngine: Record<string, unknown> = {}
  storage: Record<string, unknown> = {}
  canvas: { width: number; height: number } = { width: 480, height: 360 }

  private scratch?: ScratchWasmRuntime
  private bridge?: RuntimeBridge

  async loadProject(
    input: string | Uint8Array | ArrayBuffer | Record<string, unknown>,
  ): Promise<void> {
    const compiled = compileSb3(input)
    this.scratch = instantiate(compiled)
    this.bridge = new RuntimeBridge(this.scratch)
    this.renderer = this.bridge.rendererFacade
    const bridge = this.bridge
    this.vm = {
      runtime: bridge.runtimeFacade,
      postIOData: (device, data) => {
        if (!this.scratch || !this.bridge) return
        if (device === 'keyboard') {
          this.scratch.postKey(String(data.key ?? ''), Boolean(data.isDown))
        } else if (device === 'mouse') {
          const host = internals(this.scratch.host)
          this.scratch.postMouse(
            canvasToScratchX(data),
            canvasToScratchY(data),
            Boolean(data.isDown ?? host.mouse.down),
          )
        } else if (device === 'userData') {
          this.bridge.username = String(data.username ?? '')
        }
      },
      setTurboMode: (on) => this.scratch?.setTurboMode(on),
      stopAll: () => this.stopAll(),
    }
  }

  start(): void {}

  greenFlag(): void {
    this.scratch?.greenFlag()
  }

  step(frames = 1): void {
    for (let i = 0; i < frames; i++) {
      this.scratch?.step()
      this.bridge?.afterStep()
    }
  }

  stopAll(): void {
    this.scratch?.stopAll()
  }

  async dispose(): Promise<void> {
    this.scratch?.dispose()
  }
}

interface Failure {
  id: string
  file: string
  category: string
  error: unknown
  compileError: boolean
}

interface CategoryStats {
  total: number
  passed: number
  failed: number
  compileErrors: number
}

async function discoverFiles(): Promise<string[]> {
  const glob = new Bun.Glob('test/**/*.test.ts')
  const files: string[] = []
  for await (const file of glob.scan({ cwd: testsb3Root, onlyFiles: true })) files.push(file)
  files.sort((a, b) => (a < b ? -1 : a > b ? 1 : 0))
  return files
}

function casesFromModule(mod: Record<string, unknown>): unknown[] {
  const candidate = mod.default ?? mod.testCase ?? mod.testCases ?? mod.cases ?? mod.tests
  if (candidate === undefined || candidate === null) return []
  return Array.isArray(candidate) ? candidate : [candidate]
}

function isScratchTestCase(value: unknown): value is ScratchTestCaseLike {
  if (!value || typeof value !== 'object') return false
  const tc = value as Record<string, unknown>
  return (
    typeof tc.id === 'string' &&
    typeof tc.verify === 'function' &&
    tc.project !== undefined &&
    tc.project !== null &&
    typeof tc.project === 'object'
  )
}

function categoryFor(file: string): string {
  const parts = file.split('/')
  if (parts[0] !== 'test') return 'other'
  if (parts[1] === 'language' && parts[2]) return `language/${parts[2]}`
  if (parts[1] === 'extensions' && parts[2]) return `extensions/${parts[2]}`
  return parts[1] ?? 'other'
}

function errorFirstLine(error: unknown): string {
  if (error instanceof Error) return (error.message || error.name).split('\n')[0] ?? error.name
  return String(error).split('\n')[0] ?? String(error)
}

function rootCause(error: unknown): string {
  if (error instanceof CompileError) {
    const opcode = error.opcode ?? /Unknown opcode '([^']+)'/.exec(error.message)?.[1]
    if (opcode) return `compile: unknown opcode ${opcode}`
    return `compile: ${errorFirstLine(error)}`
  }
  const first = errorFirstLine(error)
  if (/expected .* actual .*/.test(first)) {
    const prefix = first.includes(': expected')
      ? first.slice(0, first.indexOf(': expected'))
      : 'assertion mismatch'
    return `assert: ${prefix || 'assertion mismatch'}`
  }
  if (/not found/i.test(first)) return `harness: ${first.replace(/\(sprite: .*\)/, '(sprite: …)')}`
  return first
}

async function main(): Promise<number> {
  let files = await discoverFiles()
  let filterById = false
  if (filterArg) {
    const byPath = files.filter((file) => file.includes(filterArg))
    if (byPath.length > 0) files = byPath
    else filterById = true
  }

  let total = 0
  let passed = 0
  let compileErrors = 0
  const failures: Failure[] = []
  const categories = new Map<string, CategoryStats>()

  const bump = (file: string, passedCase: boolean, compileError: boolean) => {
    const category = categoryFor(file)
    let stats = categories.get(category)
    if (!stats) {
      stats = { total: 0, passed: 0, failed: 0, compileErrors: 0 }
      categories.set(category, stats)
    }
    stats.total++
    if (passedCase) stats.passed++
    else stats.failed++
    if (compileError) stats.compileErrors++
  }

  for (const file of files) {
    let mod: Record<string, unknown>
    try {
      mod = (await import(pathToFileURL(resolve(testsb3Root, file)).href)) as Record<
        string,
        unknown
      >
    } catch (error) {
      total++
      failures.push({
        id: `(import ${file})`,
        file,
        category: categoryFor(file),
        error,
        compileError: false,
      })
      bump(file, false, false)
      continue
    }

    const rawCases = casesFromModule(mod)
    if (rawCases.length === 0) {
      total++
      const error = new Error(`No ScratchTestCase export found in ${file}`)
      failures.push({
        id: `(no cases ${file})`,
        file,
        category: categoryFor(file),
        error,
        compileError: false,
      })
      bump(file, false, false)
      continue
    }

    for (const raw of rawCases) {
      if (!isScratchTestCase(raw)) {
        total++
        const error = new Error(`Invalid ScratchTestCase in ${file}`)
        failures.push({
          id: `(invalid case ${file})`,
          file,
          category: categoryFor(file),
          error,
          compileError: false,
        })
        bump(file, false, false)
        continue
      }
      const tc = raw
      if (
        filterById &&
        filterArg &&
        !tc.id.includes(filterArg) &&
        !tc.description.includes(filterArg)
      )
        continue

      total++
      let rt: Scratch2WasmHeadlessRuntime | undefined
      let failedCompile = false
      try {
        if (process.env.TESTSB3_PROGRESS) console.error(`running ${tc.id}`)
        rt = new Scratch2WasmHeadlessRuntime()
        await rt.loadProject(JSON.stringify(tc.project))
        if (tc.setup) await tc.setup(rt)
        if (tc.autoGreenFlag !== false) rt.greenFlag()
        if (tc.run) await tc.run(rt)
        else rt.step(tc.steps ?? 5)
        await tc.verify(rt, createAssert())
        passed++
        bump(file, true, false)
      } catch (error) {
        failedCompile = error instanceof CompileError
        if (failedCompile) compileErrors++
        failures.push({
          id: tc.id,
          file,
          category: categoryFor(file),
          error,
          compileError: failedCompile,
        })
        bump(file, false, failedCompile)
      } finally {
        if (rt) {
          try {
            await rt.dispose()
          } catch {
            // Disposal must not mask the test outcome.
          }
        }
      }
    }
  }

  const failed = failures.length
  const passRate = total === 0 ? 100 : (passed / total) * 100

  console.log('')
  console.log('scratch2wasm testsb3 conformance')
  console.log('================================')
  if (filterArg) console.log(`Filter: ${filterArg}`)
  console.log(`Total: ${total}`)
  console.log(`Passed: ${passed}`)
  console.log(`Failed: ${failed}`)
  console.log(`CompileErrors: ${compileErrors}`)
  console.log(`Pass rate: ${passRate.toFixed(1)}%`)

  console.log('')
  console.log('Category breakdown:')
  console.log('category                 total  pass  fail  compile  pass%')
  for (const [category, stats] of [...categories.entries()].sort((a, b) =>
    a[0].localeCompare(b[0]),
  )) {
    const rate = stats.total === 0 ? 100 : (stats.passed / stats.total) * 100
    console.log(
      `${category.padEnd(24)} ${String(stats.total).padStart(5)} ${String(stats.passed).padStart(5)} ${String(stats.failed).padStart(5)} ${String(stats.compileErrors).padStart(8)} ${rate.toFixed(1).padStart(6)}`,
    )
  }

  if (failures.length > 0) {
    const grouped = new Map<string, { count: number; samples: string[] }>()
    for (const failure of failures) {
      const cause = rootCause(failure.error)
      let group = grouped.get(cause)
      if (!group) {
        group = { count: 0, samples: [] }
        grouped.set(cause, group)
      }
      group.count++
      if (group.samples.length < 5) group.samples.push(failure.id)
    }
    console.log('')
    console.log('Top failure root causes:')
    const rows = [...grouped.entries()].sort((a, b) => b[1].count - a[1].count).slice(0, 15)
    rows.forEach(([cause, group], index) => {
      console.log(
        `${String(index + 1).padStart(2)}. ${group.count.toString().padStart(4)}  ${cause}`,
      )
      console.log(`     samples: ${group.samples.join(', ')}`)
    })

    console.log('')
    console.log('First failures:')
    for (const failure of failures.slice(0, 20)) {
      console.log(`- ${failure.id} (${failure.file}): ${errorFirstLine(failure.error)}`)
    }
  }

  return failed === 0 ? 0 : 1
}

process.exit(await main())
