import { compileSb3, instantiate } from '../index'

const SB3_PATH =
  process.argv[2] ??
  '/home/nakasyou/.t3/userdata/attachments/8424cf53-8e6f-444e-a76a-eda0793c6a83-ff8a8927-ed0e-4dbc-a1fe-f65480bfb74a-sb3.sb3'

function assertCondition(condition: boolean, message: string): void {
  if (!condition) throw new Error(message)
}

function nonWhitePixelCount(rgba: Uint8ClampedArray): number {
  let count = 0
  for (let i = 0; i < rgba.length; i += 4) {
    if (rgba[i] !== 255 || rgba[i + 1] !== 255 || rgba[i + 2] !== 255) count++
  }
  return count
}

const bytes = new Uint8Array(await Bun.file(SB3_PATH).arrayBuffer())

const compileStart = performance.now()
const compiled = compileSb3(bytes)
const compileMs = performance.now() - compileStart

const valid = WebAssembly.validate(compiled.wasmBytes)
assertCondition(valid, 'WebAssembly.validate(compiled.wasmBytes) returned false')

const rt = await instantiate(compiled)
rt.greenFlag()

const stepStart = performance.now()
rt.steps(60)
const stepMs = performance.now() - stepStart

const frame = rt.compose()
const snapshot = rt.snapshot()
const targets = Array.isArray(snapshot.targets) ? snapshot.targets : []
const targetCount = targets.length
const cloneCount = targets.filter((target) => {
  return (
    typeof target === 'object' &&
    target !== null &&
    (target as { isClone?: unknown }).isClone === true
  )
}).length

const menu = rt.getList('_Menu')
const inv = rt.getList('_Inv')
const skin = rt.getVar('_Skin')
const nonWhitePixels = nonWhitePixelCount(frame.rgba)

console.log(`compileMs: ${compileMs.toFixed(3)}`)
console.log(`wasmBytes: ${compiled.wasmBytes.byteLength}`)
console.log(`exportedFunctions: ${compiled.scripts.length}`)
console.log(`wasmValidate: ${valid}`)
console.log(`stepMs60: ${stepMs.toFixed(3)}`)
console.log(`stepAvgMs: ${(stepMs / 60).toFixed(3)}`)
console.log(`targetCount: ${targetCount}`)
console.log(`cloneCount: ${cloneCount}`)
console.log(`_Menu.length: ${menu?.length ?? 'missing'}`)
console.log(`_Inv.length: ${inv?.length ?? 'missing'}`)
console.log(`_Skin: ${String(skin)}`)
console.log(`compose: ${frame.width}x${frame.height} rgbaBytes=${frame.rgba.byteLength}`)
console.log(`nonWhitePixels: ${nonWhitePixels}`)

assertCondition(targetCount === 37, `expected target/clone count 37, got ${targetCount}`)
assertCondition(menu !== undefined, '_Menu list is missing')
assertCondition(menu.length === 4, `expected _Menu length 4, got ${menu.length}`)
assertCondition(inv !== undefined, '_Inv list is missing')
assertCondition(inv.length === 172, `expected _Inv length 172, got ${inv.length}`)
assertCondition(
  typeof skin === 'number' && Number.isInteger(skin) && (skin === 0 || skin === 1),
  `expected _Skin integer 0 or 1, got ${String(skin)}`,
)
assertCondition(frame.width === 480, `expected compose width 480, got ${frame.width}`)
assertCondition(frame.height === 360, `expected compose height 360, got ${frame.height}`)
assertCondition(
  frame.rgba.byteLength === 480 * 360 * 4,
  `expected RGBA byte length ${480 * 360 * 4}, got ${frame.rgba.byteLength}`,
)
assertCondition(nonWhitePixels > 0, 'expected composed frame to contain non-white pixels')

console.log('paper-minecraft: PASS')
