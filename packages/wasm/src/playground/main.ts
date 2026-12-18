import './style.css'
import { compileSb3Async, CompileError, instantiate } from '../index'
import type { ScratchWasmRuntime } from '../index'
import { playgroundSamples } from './samples'

const STAGE_WIDTH = 480
const STAGE_HEIGHT = 360
const DEFAULT_FPS = 30
const MIN_FPS = 1
const MAX_FPS = 240
const MAX_STEPS_PER_RAF = 8

interface CompileStats {
  compileMs: number
  wasmBytes: number
  exportedFunctions: number
}

interface SnapshotTarget {
  name: string
  isStage: boolean
  isClone: boolean
  vars: Record<string, unknown>
}

interface SnapshotModel {
  clockMs: number
  threadCount: number
  targets: SnapshotTarget[]
}

type ProjectInput = Uint8Array | string | Record<string, unknown>

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value)
}

function finiteNumber(value: unknown, fallback = 0): number {
  return typeof value === 'number' && Number.isFinite(value) ? value : fallback
}

function requireElement<T extends HTMLElement>(id: string, constructor: new () => T): T {
  const element = document.getElementById(id)
  if (!(element instanceof constructor)) {
    throw new Error(`Missing playground element #${id}`)
  }
  return element
}

function requireCanvasContext(targetCanvas: HTMLCanvasElement): CanvasRenderingContext2D {
  const canvasContext = targetCanvas.getContext('2d')
  if (!canvasContext) throw new Error('Could not create a 2D canvas context')
  return canvasContext
}

const canvas = requireElement('stage-canvas', HTMLCanvasElement)
const context = requireCanvasContext(canvas)

const dropZone = requireElement('drop-zone', HTMLDivElement)
const fileInput = requireElement('file-input', HTMLInputElement)
const sampleSelect = requireElement('sample-select', HTMLSelectElement)
const greenFlagButton = requireElement('green-flag', HTMLButtonElement)
const stopButton = requireElement('stop', HTMLButtonElement)
const pauseButton = requireElement('pause', HTMLButtonElement)
const stepOnceButton = requireElement('step-once', HTMLButtonElement)
const targetFpsInput = requireElement('target-fps', HTMLInputElement)
const turboInput = requireElement('turbo', HTMLInputElement)
const errorBanner = requireElement('error-banner', HTMLDivElement)
const projectStatus = requireElement('project-status', HTMLElement)
const compileMsElement = requireElement('compile-ms', HTMLElement)
const wasmSizeElement = requireElement('wasm-size', HTMLElement)
const exportCountElement = requireElement('export-count', HTMLElement)
const fpsElement = requireElement('fps', HTMLElement)
const stageFpsOverlay = requireElement('stage-fps-overlay', HTMLElement)
const stepMsElement = requireElement('step-ms', HTMLElement)
const targetCountElement = requireElement('target-count', HTMLElement)
const threadCountElement = requireElement('thread-count', HTMLElement)
const clockMsElement = requireElement('clock-ms', HTMLElement)
const variablesTable = requireElement('variables-table', HTMLDivElement)

let runtime: ScratchWasmRuntime | null = null
let compileStats: CompileStats | null = null
let paused = false
let mouseIsDown = false
let targetFps = DEFAULT_FPS
let lastRafTime: number | null = null
let stepAccumulatorMs = 0
let lastInspectorUpdate = 0
const stepDurations: number[] = []
const frameTimes: number[] = []

function stepIntervalMs(): number {
  return 1000 / targetFps
}

function clampFps(raw: number): number {
  if (!Number.isFinite(raw)) return DEFAULT_FPS
  return Math.max(MIN_FPS, Math.min(MAX_FPS, Math.round(raw)))
}

function clearError(): void {
  errorBanner.hidden = true
  errorBanner.textContent = ''
}

function showError(message: string): void {
  errorBanner.hidden = false
  errorBanner.textContent = message
}

function describeError(error: unknown, prefix: string): string {
  if (error instanceof CompileError) {
    const details = [`CompileError: ${error.message}`]
    if (error.opcode) details.push(`opcode: ${error.opcode}`)
    if (error.blockId) details.push(`block: ${error.blockId}`)
    return details.join('\n')
  }
  if (error instanceof Error) return `${prefix}: ${error.message}`
  return `${prefix}: ${String(error)}`
}

function formatBytes(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KiB`
  return `${(bytes / (1024 * 1024)).toFixed(2)} MiB`
}

function formatScratchValue(value: unknown): string {
  if (typeof value === 'string') return value
  if (
    typeof value === 'number' ||
    typeof value === 'boolean' ||
    typeof value === 'bigint' ||
    typeof value === 'symbol' ||
    value === undefined
  ) {
    return String(value)
  }
  if (value === null) return 'null'
  const encoded = JSON.stringify(value)
  return encoded ?? '[unprintable value]'
}

function snapshotTarget(value: unknown): SnapshotTarget | null {
  if (!isRecord(value)) return null
  const vars: Record<string, unknown> = {}
  if (isRecord(value.vars)) {
    for (const [name, variableValue] of Object.entries(value.vars)) vars[name] = variableValue
  }
  return {
    name: typeof value.name === 'string' ? value.name : '',
    isStage: value.isStage === true,
    isClone: value.isClone === true,
    vars,
  }
}

function snapshotModel(snapshot: Record<string, unknown>): SnapshotModel {
  const rawTargets = Array.isArray(snapshot.targets) ? snapshot.targets : []
  const targets: SnapshotTarget[] = []
  for (const rawTarget of rawTargets) {
    const target = snapshotTarget(rawTarget)
    if (target) targets.push(target)
  }
  return {
    clockMs: finiteNumber(snapshot.clockMs),
    threadCount: finiteNumber(snapshot.threadCount),
    targets,
  }
}

function updateControls(): void {
  const hasRuntime = runtime !== null
  greenFlagButton.disabled = !hasRuntime
  stopButton.disabled = !hasRuntime
  pauseButton.disabled = !hasRuntime
  stepOnceButton.disabled = !hasRuntime
  pauseButton.textContent = paused ? 'Resume' : 'Pause'
}

function stageVariableEntries(stage: SnapshotTarget | undefined): Array<[string, unknown]> {
  if (!stage) return []
  const stageSource = runtime?.compiled.project.targets.find((target) => target.isStage)
  if (!stageSource) return Object.entries(stage.vars)
  const entries: Array<[string, unknown]> = []
  for (const [id, variable] of Object.entries(stageSource.variables)) {
    const name = variable[0]
    entries.push([name, stage.vars[name] ?? stage.vars[id]])
  }
  return entries
}

function updateVariablesTable(model: SnapshotModel | null): void {
  variablesTable.replaceChildren()
  const stage = model?.targets.find((target) => target.isStage)
  const entries = stageVariableEntries(stage)
  if (!stage || entries.length === 0) {
    variablesTable.classList.add('empty')
    variablesTable.textContent = 'No variables'
    return
  }
  variablesTable.classList.remove('empty')
  const table = document.createElement('table')
  const thead = document.createElement('thead')
  const headerRow = document.createElement('tr')
  for (const label of ['Name', 'Value']) {
    const header = document.createElement('th')
    header.textContent = label
    headerRow.append(header)
  }
  thead.append(headerRow)
  const tbody = document.createElement('tbody')
  for (const [name, value] of entries) {
    const row = document.createElement('tr')
    const nameCell = document.createElement('td')
    const valueCell = document.createElement('td')
    nameCell.textContent = name
    valueCell.textContent = formatScratchValue(value)
    row.append(nameCell, valueCell)
    tbody.append(row)
  }
  table.append(thead, tbody)
  variablesTable.append(table)
}

function currentSnapshot(): SnapshotModel | null {
  if (!runtime) return null
  try {
    return snapshotModel(runtime.snapshot())
  } catch {
    return null
  }
}

function updateInspector(now = performance.now()): void {
  lastInspectorUpdate = now
  compileMsElement.textContent = compileStats ? `${compileStats.compileMs.toFixed(2)} ms` : '—'
  wasmSizeElement.textContent = compileStats ? formatBytes(compileStats.wasmBytes) : '—'
  exportCountElement.textContent = compileStats ? String(compileStats.exportedFunctions) : '—'
  const fpsText = frameTimes.length > 0 ? String(frameTimes.length) : '—'
  fpsElement.textContent = fpsText
  stageFpsOverlay.textContent = `${fpsText} FPS`
  const stepAverage =
    stepDurations.length === 0
      ? 0
      : stepDurations.reduce((total, duration) => total + duration, 0) / stepDurations.length
  stepMsElement.textContent = stepDurations.length > 0 ? `${stepAverage.toFixed(3)} ms` : '—'
  const snapshot = currentSnapshot()
  if (!snapshot) {
    targetCountElement.textContent = '—'
    threadCountElement.textContent = '—'
    clockMsElement.textContent = '—'
  } else {
    const cloneCount = snapshot.targets.filter((target) => target.isClone).length
    targetCountElement.textContent = `${snapshot.targets.length} / ${cloneCount}`
    threadCountElement.textContent = String(snapshot.threadCount)
    clockMsElement.textContent = `${Math.round(snapshot.clockMs)} ms`
  }
  updateVariablesTable(snapshot)
}

function renderRuntime(): void {
  if (!runtime) {
    context.clearRect(0, 0, STAGE_WIDTH, STAGE_HEIGHT)
    return
  }
  const frame = runtime.compose()
  const rgba =
    frame.rgba.buffer instanceof ArrayBuffer
      ? (frame.rgba as Uint8ClampedArray<ArrayBuffer>)
      : new Uint8ClampedArray(frame.rgba)
  context.putImageData(new ImageData(rgba, frame.width, frame.height), 0, 0)
}

function recordStepDuration(duration: number): void {
  stepDurations.push(duration)
  if (stepDurations.length > 180) stepDurations.shift()
}

function stepRuntime(dtMs: number): void {
  if (!runtime) return
  const started = performance.now()
  try {
    runtime.step(dtMs)
    recordStepDuration(performance.now() - started)
  } catch (error) {
    paused = true
    showError(describeError(error, 'Runtime error'))
    updateControls()
  }
}

function animationFrame(now: number): void {
  const dt = lastRafTime === null ? 0 : Math.min(250, Math.max(0, now - lastRafTime))
  lastRafTime = now

  if (!paused && runtime) {
    const intervalMs = stepIntervalMs()
    stepAccumulatorMs += dt
    let stepsThisFrame = 0
    while (stepAccumulatorMs >= intervalMs && stepsThisFrame < MAX_STEPS_PER_RAF && !paused) {
      stepAccumulatorMs -= intervalMs
      stepRuntime(intervalMs)
      frameTimes.push(now)
      stepsThisFrame += 1
    }
    if (stepsThisFrame >= MAX_STEPS_PER_RAF) stepAccumulatorMs = 0
  } else {
    stepAccumulatorMs = 0
  }

  while ((frameTimes[0] ?? now) < now - 1000) frameTimes.shift()
  try {
    renderRuntime()
  } catch (error) {
    paused = true
    showError(describeError(error, 'Render error'))
    updateControls()
  }
  if (now - lastInspectorUpdate >= 150) updateInspector(now)
  requestAnimationFrame(animationFrame)
}

function disposeRuntime(): void {
  runtime?.dispose()
  runtime = null
  compileStats = null
  stepDurations.length = 0
}

let loadSequence = 0

async function loadProject(input: ProjectInput, label: string): Promise<void> {
  const sequence = ++loadSequence
  clearError()
  disposeRuntime()
  projectStatus.textContent = `Compiling ${label}…`
  updateInspector()
  const started = performance.now()
  try {
    const compiled = await compileSb3Async(input)
    if (sequence !== loadSequence) return
    const compileMs = performance.now() - started
    const nextRuntime = instantiate(compiled, { turboMode: turboInput.checked })
    runtime = nextRuntime
    compileStats = {
      compileMs,
      wasmBytes: compiled.wasmBytes.byteLength,
      exportedFunctions: compiled.scripts.length,
    }
    paused = false
    nextRuntime.greenFlag()
    projectStatus.textContent = label
  } catch (error) {
    if (sequence !== loadSequence) return
    disposeRuntime()
    paused = true
    projectStatus.textContent = `Could not compile ${label}`
    showError(describeError(error, 'Could not compile project'))
  }
  updateControls()
  updateInspector()
}

function looksLikeZip(bytes: Uint8Array): boolean {
  return (
    bytes.length >= 4 &&
    bytes[0] === 0x50 &&
    bytes[1] === 0x4b &&
    bytes[2] === 0x03 &&
    bytes[3] === 0x04
  )
}

async function loadFile(file: File): Promise<void> {
  const bytes = new Uint8Array(await file.arrayBuffer())
  const input =
    looksLikeZip(bytes) || file.name.toLowerCase().endsWith('.sb3')
      ? bytes
      : new TextDecoder().decode(bytes)
  sampleSelect.value = ''
  await loadProject(input, file.name)
}

function populateSamples(): void {
  const customOption = new Option('Custom file', '')
  customOption.hidden = true
  sampleSelect.append(customOption)
  for (const sample of playgroundSamples) {
    const option = new Option(sample.name, sample.id)
    option.title = sample.description
    sampleSelect.append(option)
  }
  sampleSelect.value = playgroundSamples[0]?.id ?? ''
}

function selectedSample(): (typeof playgroundSamples)[number] | null {
  return playgroundSamples.find((sample) => sample.id === sampleSelect.value) ?? null
}

function canvasMousePosition(event: MouseEvent): { x: number; y: number } {
  const rect = canvas.getBoundingClientRect()
  const x = ((event.clientX - rect.left) / rect.width) * STAGE_WIDTH - STAGE_WIDTH / 2
  const y = STAGE_HEIGHT / 2 - ((event.clientY - rect.top) / rect.height) * STAGE_HEIGHT
  return {
    x: Math.max(-240, Math.min(240, x)),
    y: Math.max(-180, Math.min(180, y)),
  }
}

function postMouse(event: MouseEvent): void {
  if (!runtime) return
  const position = canvasMousePosition(event)
  runtime.postMouse(position.x, position.y, mouseIsDown)
}

function isEditableTarget(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) return false
  return (
    target.isContentEditable ||
    target instanceof HTMLInputElement ||
    target instanceof HTMLSelectElement ||
    target instanceof HTMLTextAreaElement
  )
}

populateSamples()
updateControls()
updateInspector()
requestAnimationFrame(animationFrame)

const initialSample = playgroundSamples[0]
if (initialSample) void loadProject(initialSample.project, initialSample.name)

sampleSelect.addEventListener('click', (event) => {
  event.stopPropagation()
})

sampleSelect.addEventListener('change', () => {
  const sample = selectedSample()
  if (sample) void loadProject(sample.project, sample.name)
})

fileInput.addEventListener('change', () => {
  const file = fileInput.files?.[0]
  if (file) void loadFile(file)
  fileInput.value = ''
})

dropZone.addEventListener('click', (event) => {
  if (event.target instanceof Element && event.target.closest('.sample-picker')) return
  fileInput.click()
})

dropZone.addEventListener('keydown', (event) => {
  if (event.key !== 'Enter' && event.key !== ' ') return
  event.preventDefault()
  fileInput.click()
})

for (const eventName of ['dragenter', 'dragover']) {
  dropZone.addEventListener(eventName, (event) => {
    event.preventDefault()
    dropZone.classList.add('dragging')
  })
}

dropZone.addEventListener('dragleave', (event) => {
  event.preventDefault()
  dropZone.classList.remove('dragging')
})

dropZone.addEventListener('drop', (event) => {
  event.preventDefault()
  dropZone.classList.remove('dragging')
  const file = event.dataTransfer?.files[0]
  if (file) void loadFile(file)
})

greenFlagButton.addEventListener('click', () => {
  if (!runtime) return
  clearError()
  runtime.greenFlag()
  paused = false
  updateControls()
  canvas.focus()
})

stopButton.addEventListener('click', () => {
  runtime?.stopAll()
})

pauseButton.addEventListener('click', () => {
  if (!runtime) return
  paused = !paused
  updateControls()
  canvas.focus()
})

stepOnceButton.addEventListener('click', () => {
  if (!runtime) return
  paused = true
  stepAccumulatorMs = 0
  stepRuntime(stepIntervalMs())
  updateControls()
  updateInspector()
  canvas.focus()
})

targetFpsInput.addEventListener('change', () => {
  targetFps = clampFps(Number(targetFpsInput.value))
  targetFpsInput.value = String(targetFps)
  stepAccumulatorMs = 0
  frameTimes.length = 0
})

turboInput.addEventListener('change', () => {
  runtime?.setTurboMode(turboInput.checked)
})

canvas.addEventListener('mousemove', postMouse)
canvas.addEventListener('mousedown', (event) => {
  mouseIsDown = true
  postMouse(event)
  canvas.focus()
  event.preventDefault()
})
canvas.addEventListener('mouseup', (event) => {
  mouseIsDown = false
  postMouse(event)
})
canvas.addEventListener('mouseleave', (event) => {
  postMouse(event)
})
window.addEventListener('mouseup', (event) => {
  if (!mouseIsDown) return
  mouseIsDown = false
  postMouse(event)
})

window.addEventListener('keydown', (event) => {
  if (!runtime || isEditableTarget(event.target)) return
  if (event.key === ' ' || event.key.startsWith('Arrow')) event.preventDefault()
  runtime.postKey(event.key, true)
})

window.addEventListener('keyup', (event) => {
  if (!runtime || isEditableTarget(event.target)) return
  runtime.postKey(event.key, false)
})
