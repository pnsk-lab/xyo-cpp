import { unzipSync } from 'fflate'
import type {
  Sb3Block,
  Sb3Costume,
  Sb3List,
  Sb3Monitor,
  Sb3Project,
  Sb3Sound,
  Sb3Target,
  Sb3Variable,
} from './types'
import { svgLogicalSize } from './svg-size'

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value)
}

function finiteNumber(value: unknown, fallback: number): number {
  return typeof value === 'number' && Number.isFinite(value) ? value : fallback
}

function stringValue(value: unknown, fallback = ''): string {
  return typeof value === 'string' ? value : fallback
}

function wrapDirection(direction: number): number {
  const min = -179
  const period = 360
  return min + ((((direction - min) % period) + period) % period)
}

function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value))
}

function pngDimensions(data: Uint8Array | undefined): { width: number; height: number } | null {
  if (!data || data.length < 24) return null
  const signature = [137, 80, 78, 71, 13, 10, 26, 10]
  for (let i = 0; i < signature.length; i++) {
    if (data[i] !== signature[i]) return null
  }
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength)
  const width = view.getUint32(16)
  const height = view.getUint32(20)
  if (width === 0 || height === 0) return null
  return { width, height }
}

function lookupAsset(
  assets: Map<string, Uint8Array>,
  md5ext: string,
  assetId: string,
  dataFormat: string,
): Uint8Array | undefined {
  if (md5ext) {
    const byMd5ext = assets.get(md5ext)
    if (byMd5ext) return byMd5ext
  }
  if (assetId) {
    const byAssetId = assets.get(assetId)
    if (byAssetId) return byAssetId
    if (dataFormat) {
      const byAssetIdAndFormat = assets.get(`${assetId}.${dataFormat}`)
      if (byAssetIdAndFormat) return byAssetIdAndFormat
    }
  }
  return undefined
}

function arrayRecord(value: unknown): Record<string, readonly unknown[]> {
  const result: Record<string, readonly unknown[]> = {}
  if (!isRecord(value)) return result
  for (const [key, entry] of Object.entries(value)) {
    if (Array.isArray(entry)) result[key] = [...entry]
  }
  return result
}

function syntheticBlock(id: string, entry: readonly unknown[]): Sb3Block | null {
  const x = finiteNumber(entry[3], NaN)
  const y = finiteNumber(entry[4], NaN)
  let block: Sb3Block
  if (entry[0] === 12) {
    block = {
      id,
      opcode: 'data_variable',
      next: null,
      parent: null,
      inputs: {},
      fields: {
        VARIABLE: [stringValue(entry[1]), stringValue(entry[2])],
      },
      shadow: false,
      topLevel: true,
    }
  } else if (entry[0] === 13) {
    block = {
      id,
      opcode: 'data_listcontents',
      next: null,
      parent: null,
      inputs: {},
      fields: {
        LIST: [stringValue(entry[1]), stringValue(entry[2])],
      },
      shadow: false,
      topLevel: true,
    }
  } else {
    return null
  }
  if (Number.isFinite(x)) block.x = x
  if (Number.isFinite(y)) block.y = y
  return block
}

function objectBlock(id: string, raw: Record<string, unknown>): Sb3Block {
  const block: Sb3Block = {
    id,
    opcode: stringValue(raw.opcode),
    next: typeof raw.next === 'string' ? raw.next : null,
    parent: typeof raw.parent === 'string' ? raw.parent : null,
    inputs: arrayRecord(raw.inputs),
    fields: arrayRecord(raw.fields),
    shadow: Boolean(raw.shadow),
    topLevel: Boolean(raw.topLevel),
  }
  if (isRecord(raw.mutation)) block.mutation = { ...raw.mutation }
  const x = finiteNumber(raw.x, NaN)
  const y = finiteNumber(raw.y, NaN)
  if (Number.isFinite(x)) block.x = x
  if (Number.isFinite(y)) block.y = y
  return block
}

function uniqueId(base: string, index: number, blocks: Record<string, Sb3Block>): string {
  let id = base || `compact-${index}`
  if (!(id in blocks)) return id
  id = `${id}-${index}`
  let suffix = 2
  while (id in blocks) {
    id = `${base || `compact-${index}`}-${index}-${suffix}`
    suffix++
  }
  return id
}

function normalizeBlocks(value: unknown): Record<string, Sb3Block> {
  const blocks: Record<string, Sb3Block> = {}
  if (Array.isArray(value)) {
    value.forEach((entry, index) => {
      if (Array.isArray(entry)) {
        const base = stringValue(entry[2])
        const block = syntheticBlock(uniqueId(base, index, blocks), entry)
        if (block) blocks[block.id] = block
      } else if (isRecord(entry)) {
        const base = stringValue(entry.id)
        const id = uniqueId(base, index, blocks)
        blocks[id] = objectBlock(id, entry)
      }
    })
    return blocks
  }
  if (!isRecord(value)) return blocks
  for (const [id, entry] of Object.entries(value)) {
    if (Array.isArray(entry)) {
      const block = syntheticBlock(id, entry)
      if (block) blocks[id] = block
    } else if (isRecord(entry)) {
      blocks[id] = objectBlock(id, entry)
    }
  }
  return blocks
}

function normalizeVariables(value: unknown): Record<string, Sb3Variable> {
  const variables: Record<string, Sb3Variable> = {}
  if (!isRecord(value)) return variables
  for (const [id, entry] of Object.entries(value)) {
    if (Array.isArray(entry) && entry.length >= 2) {
      variables[id] = [stringValue(entry[0]), entry[1]]
    }
  }
  return variables
}

function normalizeLists(value: unknown): Record<string, Sb3List> {
  const lists: Record<string, Sb3List> = {}
  if (!isRecord(value)) return lists
  for (const [id, entry] of Object.entries(value)) {
    if (Array.isArray(entry) && entry.length >= 2) {
      lists[id] = [stringValue(entry[0]), Array.isArray(entry[1]) ? [...entry[1]] : []]
    }
  }
  return lists
}

function normalizeBroadcasts(value: unknown): Record<string, string> {
  const broadcasts: Record<string, string> = {}
  if (!isRecord(value)) return broadcasts
  for (const [id, entry] of Object.entries(value)) {
    if (typeof entry === 'string') broadcasts[id] = entry
  }
  return broadcasts
}

function normalizeCostume(
  raw: Record<string, unknown>,
  isStage: boolean,
  assets: Map<string, Uint8Array>,
): Sb3Costume {
  const assetId = stringValue(raw.assetId)
  const dataFormat = stringValue(raw.dataFormat)
  let md5ext = stringValue(raw.md5ext)
  if (!md5ext && assetId && dataFormat) md5ext = `${assetId}.${dataFormat}`
  const data = lookupAsset(assets, md5ext, assetId, dataFormat)
  const bitmapResolutionRaw = finiteNumber(raw.bitmapResolution, 1)
  const bitmapResolution = bitmapResolutionRaw > 0 ? bitmapResolutionRaw : 1
  const pngSize = pngDimensions(data)
  const svgSize = data && dataFormat.toLowerCase() === 'svg' ? svgLogicalSize(data) : null
  const fallback = isStage ? { width: 480, height: 360 } : { width: 100, height: 100 }
  const rawWidth = finiteNumber(raw.width, NaN)
  const rawHeight = finiteNumber(raw.height, NaN)
  let width = fallback.width
  let height = fallback.height
  let logicalWidth = width
  let logicalHeight = height
  if (pngSize) {
    width = pngSize.width
    height = pngSize.height
    logicalWidth = width / bitmapResolution
    logicalHeight = height / bitmapResolution
  } else if (svgSize) {
    width = svgSize.width
    height = svgSize.height
    logicalWidth = svgSize.width
    logicalHeight = svgSize.height
  } else if (Number.isFinite(rawWidth) && Number.isFinite(rawHeight)) {
    width = rawWidth
    height = rawHeight
    logicalWidth = rawWidth
    logicalHeight = rawHeight
  }
  const costume: Sb3Costume = {
    name: stringValue(raw.name),
    assetId,
    md5ext,
    dataFormat,
    bitmapResolution,
    rotationCenterX: finiteNumber(raw.rotationCenterX, 0),
    rotationCenterY: finiteNumber(raw.rotationCenterY, 0),
    width,
    height,
    logicalWidth,
    logicalHeight,
  }
  if (data) costume.data = data
  return costume
}

function normalizeSound(raw: Record<string, unknown>, assets: Map<string, Uint8Array>): Sb3Sound {
  const assetId = stringValue(raw.assetId)
  const dataFormat = stringValue(raw.dataFormat)
  let md5ext = stringValue(raw.md5ext)
  if (!md5ext && assetId && dataFormat) md5ext = `${assetId}.${dataFormat}`
  const data = lookupAsset(assets, md5ext, assetId, dataFormat)
  const sound: Sb3Sound = {
    name: stringValue(raw.name),
    assetId,
    md5ext,
    dataFormat,
    rate: finiteNumber(raw.rate, 0),
    sampleCount: finiteNumber(raw.sampleCount, 0),
  }
  if (data) sound.data = data
  return sound
}

function normalizeTarget(raw: Record<string, unknown>, assets: Map<string, Uint8Array>): Sb3Target {
  const isStage = Boolean(raw.isStage)
  const costumes = Array.isArray(raw.costumes)
    ? raw.costumes.filter(isRecord).map((costume) => normalizeCostume(costume, isStage, assets))
    : []
  const sounds = Array.isArray(raw.sounds)
    ? raw.sounds.filter(isRecord).map((sound) => normalizeSound(sound, assets))
    : []
  const currentCostumeRaw = finiteNumber(raw.currentCostume, 0)
  const currentCostume = clamp(Math.trunc(currentCostumeRaw), 0, Math.max(0, costumes.length - 1))
  return {
    name: stringValue(raw.name, isStage ? 'Stage' : ''),
    isStage,
    variables: normalizeVariables(raw.variables),
    lists: normalizeLists(raw.lists),
    broadcasts: normalizeBroadcasts(raw.broadcasts),
    blocks: normalizeBlocks(raw.blocks),
    currentCostume,
    costumes,
    sounds,
    volume: finiteNumber(raw.volume, 100),
    layerOrder: finiteNumber(raw.layerOrder, 0),
    visible: raw.visible === undefined ? true : Boolean(raw.visible),
    x: finiteNumber(raw.x, 0),
    y: finiteNumber(raw.y, 0),
    size: finiteNumber(raw.size, 100),
    direction: wrapDirection(finiteNumber(raw.direction, 90)),
    draggable: Boolean(raw.draggable),
    rotationStyle: stringValue(raw.rotationStyle, 'all around'),
  }
}

function normalizeMonitor(raw: Record<string, unknown>): Sb3Monitor {
  return {
    id: stringValue(raw.id),
    opcode: stringValue(raw.opcode),
    params: isRecord(raw.params) ? { ...raw.params } : {},
    spriteName: typeof raw.spriteName === 'string' ? raw.spriteName : null,
    visible: Boolean(raw.visible),
  }
}

function isZip(bytes: Uint8Array): boolean {
  return (
    bytes.length >= 4 &&
    bytes[0] === 0x50 &&
    bytes[1] === 0x4b &&
    bytes[2] === 0x03 &&
    bytes[3] === 0x04
  )
}

export function parseSb3(
  input: Uint8Array | ArrayBuffer | string | Record<string, unknown>,
): Sb3Project {
  const assets = new Map<string, Uint8Array>()
  let raw: unknown

  if (typeof input === 'string') {
    raw = JSON.parse(input)
  } else if (input instanceof Uint8Array || input instanceof ArrayBuffer) {
    const bytes = input instanceof ArrayBuffer ? new Uint8Array(input) : input
    if (isZip(bytes)) {
      const files = unzipSync(bytes)
      const projectBytes = files['project.json']
      if (!projectBytes) {
        throw new Error('SB3 archive is missing project.json')
      }
      for (const [name, data] of Object.entries(files)) {
        if (name !== 'project.json') assets.set(name, data)
      }
      raw = JSON.parse(new TextDecoder().decode(projectBytes))
    } else {
      raw = JSON.parse(new TextDecoder().decode(bytes))
    }
  } else if (isRecord(input)) {
    raw = input
  } else {
    throw new TypeError('parseSb3: unsupported input type')
  }

  if (!isRecord(raw)) {
    throw new TypeError('parseSb3: project must be a JSON object')
  }
  if (!Array.isArray(raw.targets)) {
    throw new TypeError('parseSb3: project.targets must be an array')
  }

  const targets = raw.targets.filter(isRecord).map((target) => normalizeTarget(target, assets))
  raw.targets.filter(isRecord).forEach((rawTarget, index) => {
    const target = targets[index]
    if (target && !target.isStage && rawTarget.layerOrder === undefined) target.layerOrder = index
  })
  const monitors = Array.isArray(raw.monitors)
    ? raw.monitors.filter(isRecord).map(normalizeMonitor)
    : []
  const extensions = Array.isArray(raw.extensions)
    ? raw.extensions.filter((extension): extension is string => typeof extension === 'string')
    : []

  return { targets, monitors, extensions, assets }
}
