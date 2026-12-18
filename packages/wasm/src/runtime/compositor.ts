export const WIDTH = 480
export const HEIGHT = 360

export type RGBA = readonly [number, number, number, number]
export type RotationStyle = 'all around' | 'left-right' | "don't rotate"

export interface CompositorCostume {
  width?: number
  height?: number
  logicalWidth?: number
  logicalHeight?: number
  pixelWidth?: number
  pixelHeight?: number
  bitmapResolution?: number
  rgba?: Uint8ClampedArray | Uint8Array | readonly number[]
  pixels?: Uint8ClampedArray | Uint8Array | readonly number[]
  data?: Uint8ClampedArray | Uint8Array | readonly number[]
  bitmap?: Uint8ClampedArray | Uint8Array | readonly number[]
  originX?: number
  originY?: number
  centerX?: number
  centerY?: number
  rotationCenterX?: number
  rotationCenterY?: number
  fillColor?: RGBA | readonly number[]
  color?: RGBA | readonly number[] | string | number
}

export interface CompositorSprite {
  x: number
  y: number
  size?: number
  scale?: number
  direction?: number
  rotation?: number
  heading?: number
  rotationStyle?: RotationStyle | string
  rotation_style?: RotationStyle | string
  rotationMode?: RotationStyle | string
  visible?: boolean
  isVisible?: boolean
  hidden?: boolean
  layerOrder?: number
  layer?: number
  zIndex?: number
  order?: number
  ghost?: number
  brightness?: number
  effects?: { ghost?: number; brightness?: number }
  graphicEffects?: { ghost?: number; brightness?: number }
  costume?: CompositorCostume | Uint8ClampedArray | Uint8Array | readonly number[] | null
  costumes?: Array<CompositorCostume | Uint8ClampedArray | Uint8Array | readonly number[]>
  currentCostume?: CompositorCostume | Uint8ClampedArray | Uint8Array | readonly number[]
  currentCostumeIndex?: number
  costumeIndex?: number
  width?: number
  height?: number
  logicalWidth?: number
  logicalHeight?: number
  pixelWidth?: number
  pixelHeight?: number
  bitmapResolution?: number
  costumeWidth?: number
  costumeHeight?: number
  rgba?: Uint8ClampedArray | Uint8Array | readonly number[]
  pixels?: Uint8ClampedArray | Uint8Array | readonly number[]
  data?: Uint8ClampedArray | Uint8Array | readonly number[]
  originX?: number
  originY?: number
  centerX?: number
  centerY?: number
  color?: RGBA | readonly number[] | string | number
  fillColor?: RGBA | readonly number[] | string | number
  fill?: RGBA | readonly number[]
}

type PixelSource = Uint8ClampedArray | Uint8Array | readonly number[] | undefined

interface ResolvedSprite {
  x: number
  y: number
  scale: number
  direction: number
  rotationStyle: 'all' | 'left-right' | 'none'
  visible: boolean
  layerOrder: number
  ghostFactor: number
  brightness: number
  width: number
  height: number
  pixelWidth: number
  pixelHeight: number
  rgba: Uint8ClampedArray | Uint8Array | readonly number[] | null
  fill: [number, number, number, number]
  originX: number
  originY: number
}

function clamp(value: number, min: number, max: number): number {
  return value < min ? min : value > max ? max : value
}

function finiteDimension(value: number | undefined, fallback: number): number {
  return typeof value === 'number' && Number.isFinite(value) ? Math.max(0, value) : fallback
}

function normalizeColor(
  color: RGBA | readonly number[] | string | number | undefined,
  fallback: [number, number, number, number],
): [number, number, number, number] {
  if (Array.isArray(color) || ArrayBuffer.isView(color)) {
    const arr = color as readonly number[]
    if (arr.length >= 4) return [arr[0] ?? 255, arr[1] ?? 0, arr[2] ?? 0, arr[3] ?? 255]
    if (arr.length === 3) return [arr[0] ?? 255, arr[1] ?? 0, arr[2] ?? 0, 255]
    return fallback
  }
  if (typeof color === 'number') {
    return [(color >> 16) & 255, (color >> 8) & 255, color & 255, 255]
  }
  if (typeof color === 'string') {
    const hex = color.replace(/^#/, '')
    if (/^[0-9a-fA-F]{6}$/.test(hex)) {
      const value = parseInt(hex, 16)
      return [(value >> 16) & 255, (value >> 8) & 255, value & 255, 255]
    }
    if (/^[0-9a-fA-F]{8}$/.test(hex)) {
      const value = parseInt(hex, 16)
      return [(value >> 24) & 255, (value >> 16) & 255, (value >> 8) & 255, value & 255]
    }
  }
  return fallback
}

function applyBrightness(
  r: number,
  g: number,
  b: number,
  brightness: number,
): [number, number, number] {
  const t = clamp(brightness, -100, 100) / 100
  if (t > 0) return [r + (255 - r) * t, g + (255 - g) * t, b + (255 - b) * t]
  if (t < 0) return [r * (1 + t), g * (1 + t), b * (1 + t)]
  return [r, g, b]
}

function blendPixel(
  target: Uint8ClampedArray,
  px: number,
  py: number,
  r: number,
  g: number,
  b: number,
  a: number,
): void {
  if (px < 0 || py < 0 || px >= WIDTH || py >= HEIGHT || a <= 0) return
  const idx = (py * WIDTH + px) * 4
  const sa = clamp(a, 0, 1)
  const da = target[idx + 3]! / 255
  const outA = sa + da * (1 - sa)
  if (outA <= 0) {
    target[idx] = 0
    target[idx + 1] = 0
    target[idx + 2] = 0
    target[idx + 3] = 0
    return
  }
  const dw = da * (1 - sa)
  target[idx] = (r * sa + target[idx]! * dw) / outA
  target[idx + 1] = (g * sa + target[idx + 1]! * dw) / outA
  target[idx + 2] = (b * sa + target[idx + 2]! * dw) / outA
  target[idx + 3] = outA * 255
}

function normalizeRotationStyle(raw: string | undefined): ResolvedSprite['rotationStyle'] {
  if (!raw) return 'all'
  const key = raw.toLowerCase().replace(/[_-]/g, ' ').replace(/\s+/g, ' ').trim()
  if (key === 'left right' || key === 'leftright' || key === 'left-right') return 'left-right'
  if (
    key === 'dont rotate' ||
    key === "don't rotate" ||
    key === 'don t rotate' ||
    key === 'none' ||
    key === 'fixed'
  ) {
    return 'none'
  }
  return 'all'
}

function pickPixels(...sources: PixelSource[]): PixelSource {
  for (const source of sources) {
    if (source && (ArrayBuffer.isView(source) || Array.isArray(source)) && source.length > 0) {
      return source
    }
  }
  return undefined
}

function pixelLength(source: PixelSource): number {
  return source ? source.length : 0
}

function resolveSprite(sprite: CompositorSprite): ResolvedSprite {
  const anySprite = sprite as unknown as Record<string, unknown>

  let costumeRaw: unknown = sprite.costume ?? sprite.currentCostume ?? undefined
  if (costumeRaw === undefined && sprite.costumes && sprite.costumes.length > 0) {
    const index = sprite.currentCostumeIndex ?? sprite.costumeIndex ?? 0
    costumeRaw = sprite.costumes[index] ?? sprite.costumes[0]
  }

  let costumeObj: CompositorCostume | null = null
  let costumePixels: PixelSource
  if (
    costumeRaw &&
    typeof costumeRaw === 'object' &&
    !ArrayBuffer.isView(costumeRaw) &&
    !Array.isArray(costumeRaw)
  ) {
    costumeObj = costumeRaw as CompositorCostume
    costumePixels = pickPixels(
      costumeObj.rgba,
      costumeObj.pixels,
      costumeObj.data,
      costumeObj.bitmap,
    )
  } else if (ArrayBuffer.isView(costumeRaw) || Array.isArray(costumeRaw)) {
    costumePixels = costumeRaw as PixelSource
  } else {
    costumePixels = undefined
  }

  const directPixels = pickPixels(sprite.rgba, sprite.pixels, sprite.data)
  const rgba = costumePixels ?? directPixels ?? null

  const bitmapResolutionRaw =
    costumeObj?.bitmapResolution ?? (anySprite.bitmapResolution as number | undefined) ?? 1
  const bitmapResolution =
    typeof bitmapResolutionRaw === 'number' &&
    Number.isFinite(bitmapResolutionRaw) &&
    bitmapResolutionRaw > 0
      ? bitmapResolutionRaw
      : 1

  let rasterWidth =
    costumeObj?.width ??
    sprite.costumeWidth ??
    sprite.width ??
    (anySprite.costume_width as number | undefined)
  let rasterHeight =
    costumeObj?.height ??
    sprite.costumeHeight ??
    sprite.height ??
    (anySprite.costume_height as number | undefined)

  if (rgba && (rasterWidth === undefined || rasterHeight === undefined)) {
    const pixels = rgba.length / 4
    if (rasterWidth !== undefined && rasterHeight === undefined) {
      rasterHeight = Math.floor(pixels / rasterWidth)
    } else if (rasterHeight !== undefined && rasterWidth === undefined) {
      rasterWidth = Math.floor(pixels / rasterHeight)
    } else {
      rasterWidth = Math.max(1, Math.round(Math.sqrt(pixels)))
      rasterHeight = Math.floor(pixels / rasterWidth)
    }
  }
  rasterWidth = Math.max(1, finiteDimension(rasterWidth, 48))
  rasterHeight = Math.max(1, finiteDimension(rasterHeight, 48))

  const width = finiteDimension(
    costumeObj?.logicalWidth ?? (anySprite.logicalWidth as number | undefined),
    rasterWidth / bitmapResolution,
  )
  const height = finiteDimension(
    costumeObj?.logicalHeight ?? (anySprite.logicalHeight as number | undefined),
    rasterHeight / bitmapResolution,
  )
  const pixelWidth = Math.max(
    1,
    Math.round(
      finiteDimension(
        costumeObj?.pixelWidth ?? (anySprite.pixelWidth as number | undefined),
        rasterWidth,
      ),
    ),
  )
  const pixelHeight = Math.max(
    1,
    Math.round(
      finiteDimension(
        costumeObj?.pixelHeight ?? (anySprite.pixelHeight as number | undefined),
        rasterHeight,
      ),
    ),
  )
  if (rgba && pixelLength(rgba as PixelSource) < pixelWidth * pixelHeight * 4) {
    // Truncated buffers are sampled defensively below; keep declared size.
  }

  const originObj = (anySprite.origin ?? costumeObj?.originX) as unknown
  const originPair =
    originObj && typeof originObj === 'object' && !Array.isArray(originObj)
      ? (originObj as { x?: number; y?: number })
      : null
  const rotationCenterX =
    typeof costumeObj?.rotationCenterX === 'number' && Number.isFinite(costumeObj.rotationCenterX)
      ? costumeObj.rotationCenterX / bitmapResolution
      : undefined
  const rotationCenterY =
    typeof costumeObj?.rotationCenterY === 'number' && Number.isFinite(costumeObj.rotationCenterY)
      ? costumeObj.rotationCenterY / bitmapResolution
      : undefined
  const originX =
    sprite.originX ??
    sprite.centerX ??
    costumeObj?.originX ??
    costumeObj?.centerX ??
    rotationCenterX ??
    originPair?.x ??
    width / 2
  const originY =
    sprite.originY ??
    sprite.centerY ??
    costumeObj?.originY ??
    costumeObj?.centerY ??
    rotationCenterY ??
    originPair?.y ??
    height / 2

  const sizeRaw = sprite.size ?? (anySprite.sizePercent as number | undefined)
  let size = 100
  if (sizeRaw !== undefined) size = sizeRaw
  else if (sprite.scale !== undefined) size = sprite.scale <= 3 ? sprite.scale * 100 : sprite.scale

  const ghostRaw =
    sprite.ghost ??
    sprite.effects?.ghost ??
    sprite.graphicEffects?.ghost ??
    (anySprite.effectGhost as number | undefined) ??
    0
  const brightnessRaw =
    sprite.brightness ??
    sprite.effects?.brightness ??
    sprite.graphicEffects?.brightness ??
    (anySprite.effectBrightness as number | undefined) ??
    0

  const fill = normalizeColor(
    costumeObj?.fillColor ?? costumeObj?.color,
    normalizeColor(sprite.fillColor ?? sprite.color ?? sprite.fill, [255, 0, 0, 255]),
  )

  return {
    x: sprite.x,
    y: sprite.y,
    scale: Math.max(0, size / 100),
    direction: sprite.direction ?? sprite.rotation ?? sprite.heading ?? 90,
    rotationStyle: normalizeRotationStyle(
      (sprite.rotationStyle ?? sprite.rotation_style ?? sprite.rotationMode) as string | undefined,
    ),
    visible:
      sprite.visible ?? sprite.isVisible ?? (sprite.hidden !== undefined ? !sprite.hidden : true),
    layerOrder: sprite.layerOrder ?? sprite.layer ?? sprite.zIndex ?? sprite.order ?? 0,
    ghostFactor: (100 - clamp(ghostRaw, 0, 100)) / 100,
    brightness: clamp(brightnessRaw, -100, 100),
    width,
    height,
    pixelWidth,
    pixelHeight,
    rgba: rgba as ResolvedSprite['rgba'],
    fill,
    originX,
    originY,
  }
}

function rotationRadians(resolved: ResolvedSprite): number {
  if (resolved.rotationStyle !== 'all') return 0
  return ((resolved.direction - 90) * Math.PI) / 180
}

function isLeftRightFlipped(resolved: ResolvedSprite): boolean {
  if (resolved.rotationStyle !== 'left-right') return false
  const radians = (resolved.direction * Math.PI) / 180
  return Math.sin(radians) < -1e-9
}

function sampleSprite(
  resolved: ResolvedSprite,
  canvasX: number,
  canvasY: number,
): [number, number, number, number] | null {
  if (resolved.scale <= 0 || resolved.ghostFactor <= 0) return null
  const centerX = WIDTH / 2 + resolved.x
  const centerY = HEIGHT / 2 - resolved.y
  const dx = canvasX - centerX
  const dy = canvasY - centerY
  const theta = rotationRadians(resolved)
  const cos = Math.cos(theta)
  const sin = Math.sin(theta)
  let rx = dx * cos + dy * sin
  const ry = -dx * sin + dy * cos
  if (resolved.rotationStyle === 'left-right' && isLeftRightFlipped(resolved)) rx = -rx

  if (resolved.width <= 0 || resolved.height <= 0) return null
  const localX = rx / resolved.scale + resolved.originX
  const localY = ry / resolved.scale + resolved.originY
  if (localX < 0 || localY < 0 || localX >= resolved.width || localY >= resolved.height) {
    return null
  }
  const sx = Math.floor((localX * resolved.pixelWidth) / resolved.width)
  const sy = Math.floor((localY * resolved.pixelHeight) / resolved.height)
  if (sx < 0 || sy < 0 || sx >= resolved.pixelWidth || sy >= resolved.pixelHeight) return null

  let r: number
  let g: number
  let b: number
  let a: number
  if (resolved.rgba) {
    const idx = (sy * resolved.pixelWidth + sx) * 4
    if (idx + 3 >= resolved.rgba.length) return null
    r = resolved.rgba[idx] ?? 0
    g = resolved.rgba[idx + 1] ?? 0
    b = resolved.rgba[idx + 2] ?? 0
    a = (resolved.rgba[idx + 3] ?? 0) / 255
  } else {
    r = resolved.fill[0]
    g = resolved.fill[1]
    b = resolved.fill[2]
    a = resolved.fill[3] / 255
  }
  if (a <= 0) return null
  const [br, bg, bb] = applyBrightness(r, g, b, resolved.brightness)
  return [br, bg, bb, a * resolved.ghostFactor]
}

interface Bounds {
  minX: number
  minY: number
  maxX: number
  maxY: number
}

function spriteBounds(resolved: ResolvedSprite): Bounds {
  const centerX = WIDTH / 2 + resolved.x
  const centerY = HEIGHT / 2 - resolved.y
  const theta = rotationRadians(resolved)
  const cos = Math.cos(theta)
  const sin = Math.sin(theta)
  const flip = resolved.rotationStyle === 'left-right' && isLeftRightFlipped(resolved)
  const corners: Array<[number, number]> = [
    [-resolved.originX, -resolved.originY],
    [resolved.width - resolved.originX, -resolved.originY],
    [-resolved.originX, resolved.height - resolved.originY],
    [resolved.width - resolved.originX, resolved.height - resolved.originY],
  ]
  let minX = Infinity
  let minY = Infinity
  let maxX = -Infinity
  let maxY = -Infinity
  for (const [lx0, ly0] of corners) {
    const lx = (flip ? -lx0 : lx0) * resolved.scale
    const ly = ly0 * resolved.scale
    const px = centerX + lx * cos - ly * sin
    const py = centerY + lx * sin + ly * cos
    if (px < minX) minX = px
    if (py < minY) minY = py
    if (px > maxX) maxX = px
    if (py > maxY) maxY = py
  }
  return { minX, minY, maxX, maxY }
}

function renderedDirectionAndScale(resolved: ResolvedSprite): {
  direction: number
  scaleX: number
  scaleY: number
} {
  if (resolved.rotationStyle === 'none') {
    return { direction: 90, scaleX: resolved.scale, scaleY: resolved.scale }
  }
  if (resolved.rotationStyle === 'left-right') {
    return {
      direction: 90,
      scaleX: resolved.direction < 0 ? -resolved.scale : resolved.scale,
      scaleY: resolved.scale,
    }
  }
  return { direction: resolved.direction, scaleX: resolved.scale, scaleY: resolved.scale }
}

function scratchAABB(resolved: ResolvedSprite): Bounds {
  const rendered = renderedDirectionAndScale(resolved)
  const theta = ((270 - rendered.direction) * Math.PI) / 180
  const cos = Math.cos(theta)
  const sin = Math.sin(theta)
  const scaleX = rendered.scaleX
  const scaleY = rendered.scaleY
  const adjustedX = (resolved.originX - resolved.width / 2) * scaleX
  const adjustedY = -((resolved.originY - resolved.height / 2) * scaleY)
  const centerX = resolved.x + cos * adjustedX - sin * adjustedY
  const centerY = resolved.y + sin * adjustedX + cos * adjustedY
  const halfWidth =
    (Math.abs(resolved.width * scaleX * cos) + Math.abs(resolved.height * scaleY * sin)) / 2
  const halfHeight =
    (Math.abs(resolved.width * scaleX * sin) + Math.abs(resolved.height * scaleY * cos)) / 2
  return {
    minX: centerX - halfWidth,
    maxX: centerX + halfWidth,
    minY: centerY - halfHeight,
    maxY: centerY + halfHeight,
  }
}

function renderSpriteInto(target: Uint8ClampedArray, resolved: ResolvedSprite): void {
  const bounds = spriteBounds(resolved)
  const x0 = clamp(Math.floor(bounds.minX), 0, WIDTH - 1)
  const x1 = clamp(Math.ceil(bounds.maxX) - 1, 0, WIDTH - 1)
  const y0 = clamp(Math.floor(bounds.minY), 0, HEIGHT - 1)
  const y1 = clamp(Math.ceil(bounds.maxY) - 1, 0, HEIGHT - 1)
  for (let py = y0; py <= y1; py++) {
    for (let px = x0; px <= x1; px++) {
      const sampled = sampleSprite(resolved, px, py)
      if (sampled) blendPixel(target, px, py, sampled[0], sampled[1], sampled[2], sampled[3])
    }
  }
}

export class SoftwareCompositor {
  static readonly WIDTH = WIDTH
  static readonly HEIGHT = HEIGHT

  readonly width = WIDTH
  readonly height = HEIGHT

  penLayer: Uint8ClampedArray = new Uint8ClampedArray(WIDTH * HEIGHT * 4)
  framebuffer: Uint8ClampedArray | null = null

  penClear(): void {
    this.penLayer.fill(0)
  }

  clear(): void {
    this.penClear()
  }

  penPoint1Opaque(x: number, y: number, r: number, g: number, b: number): void {
    const px = Math.floor(x + 240.5)
    const py = Math.floor(179.5 - y)
    if (px < 0 || py < 0 || px >= WIDTH || py >= HEIGHT) return
    const idx = (py * WIDTH + px) * 4
    const layer = this.penLayer
    layer[idx] = r
    layer[idx + 1] = g
    layer[idx + 2] = b
    layer[idx + 3] = 255
  }

  penPoint(x: number, y: number, diameter: number, rgba: RGBA | readonly number[]): void {
    if (
      diameter <= 1 &&
      diameter > 0 &&
      x === x &&
      y === y &&
      (Array.isArray(rgba) || ArrayBuffer.isView(rgba))
    ) {
      const arr = rgba as readonly number[]
      if (arr.length >= 4 && arr[3] === 255) {
        const px = Math.floor(x + 240.5)
        const py = Math.floor(179.5 - y)
        if (px < 0 || py < 0 || px >= WIDTH || py >= HEIGHT) return
        const idx = (py * WIDTH + px) * 4
        const layer = this.penLayer
        layer[idx] = arr[0] as number
        layer[idx + 1] = arr[1] as number
        layer[idx + 2] = arr[2] as number
        layer[idx + 3] = 255
        return
      }
    }
    this.penLine(x, y, x, y, diameter, rgba)
  }

  penLine(
    x1: number,
    y1: number,
    x2: number,
    y2: number,
    diameter: number,
    rgba: RGBA | readonly number[],
  ): void {
    if (
      x1 === x2 &&
      y1 === y2 &&
      diameter <= 1 &&
      diameter > 0 &&
      (Array.isArray(rgba) || ArrayBuffer.isView(rgba))
    ) {
      const arr = rgba as readonly number[]
      if (arr.length >= 4 && arr[3] === 255) {
        const px = Math.floor(x1 + 240.5)
        const py = Math.floor(179.5 - y1)
        if (px < 0 || py < 0 || px >= WIDTH || py >= HEIGHT) return
        const idx = (py * WIDTH + px) * 4
        const layer = this.penLayer
        layer[idx] = arr[0] as number
        layer[idx + 1] = arr[1] as number
        layer[idx + 2] = arr[2] as number
        layer[idx + 3] = 255
        return
      }
    }
    const alignmentOffset = diameter === 1 || diameter === 3 ? 0.5 : 0
    const sx1 = x1 + alignmentOffset
    const sy1 = y1 + alignmentOffset
    const sx2 = x2 + alignmentOffset
    const sy2 = y2 + alignmentOffset
    const cx1 = WIDTH / 2 + sx1
    const cy1 = HEIGHT / 2 - sy1
    const cx2 = WIDTH / 2 + sx2
    const cy2 = HEIGHT / 2 - sy2
    const radius = Math.max(0, diameter / 2)
    const coverageRadius = radius + 0.5
    const coverageRadiusSq = coverageRadius * coverageRadius
    const [r, g, b, a] = normalizeColor(rgba, [0, 0, 0, 255])
    const sourceAlpha = a / 255
    if (sourceAlpha <= 0 || coverageRadius <= 0) return

    const expand = coverageRadius + 0.5
    const x0 = clamp(Math.floor(Math.min(cx1, cx2) - expand), 0, WIDTH - 1)
    const x1b = clamp(Math.ceil(Math.max(cx1, cx2) + expand), 0, WIDTH - 1)
    const y0 = clamp(Math.floor(Math.min(cy1, cy2) - expand), 0, HEIGHT - 1)
    const y1b = clamp(Math.ceil(Math.max(cy1, cy2) + expand), 0, HEIGHT - 1)
    const vx = cx2 - cx1
    const vy = cy2 - cy1
    const lengthSq = vx * vx + vy * vy
    const layer = this.penLayer

    for (let py = y0; py <= y1b; py++) {
      const sampleY = py + 0.5
      const wy0 = sampleY - cy1
      for (let px = x0; px <= x1b; px++) {
        const sampleX = px + 0.5
        const wx = sampleX - cx1
        let t = 0
        if (lengthSq > 0) {
          t = (wx * vx + wy0 * vy) / lengthSq
          if (t < 0) t = 0
          else if (t > 1) t = 1
        }
        const closestX = cx1 + t * vx
        const closestY = cy1 + t * vy
        const dx = sampleX - closestX
        const dy = sampleY - closestY
        const distanceSq = dx * dx + dy * dy
        if (distanceSq >= coverageRadiusSq) continue
        const coverage = coverageRadius - Math.sqrt(distanceSq)
        const alpha = sourceAlpha * (coverage >= 1 ? 1 : coverage)
        if (alpha > 0) blendPixel(layer, px, py, r, g, b, alpha)
      }
    }
  }

  penStamp(sprite: CompositorSprite): void {
    const resolved = resolveSprite(sprite)
    resolved.visible = true
    renderSpriteInto(this.penLayer, resolved)
  }

  compose(
    stageBg?: RGBA | readonly number[],
    sprites?: CompositorSprite[],
    stageBackdrop?: CompositorSprite | null,
  ): { width: number; height: number; rgba: Uint8ClampedArray }
  compose(sprites?: CompositorSprite[]): { width: number; height: number; rgba: Uint8ClampedArray }
  compose(
    stageBgOrSprites: RGBA | readonly number[] | CompositorSprite[] = [255, 255, 255, 255],
    maybeSprites: CompositorSprite[] = [],
    stageBackdrop: CompositorSprite | null = null,
  ): { width: number; height: number; rgba: Uint8ClampedArray } {
    let stageBg: readonly number[]
    let sprites: CompositorSprite[]
    const first = Array.isArray(stageBgOrSprites) ? stageBgOrSprites[0] : undefined
    if (Array.isArray(stageBgOrSprites) && first !== undefined && typeof first === 'object') {
      stageBg = [255, 255, 255, 255]
      sprites = stageBgOrSprites as CompositorSprite[]
    } else {
      stageBg = stageBgOrSprites as readonly number[]
      sprites = maybeSprites
    }

    const frame = new Uint8ClampedArray(WIDTH * HEIGHT * 4)
    const [br, bg, bb, ba] = normalizeColor(stageBg as RGBA, [255, 255, 255, 255])
    for (let i = 0; i < WIDTH * HEIGHT; i++) {
      const idx = i * 4
      frame[idx] = br
      frame[idx + 1] = bg
      frame[idx + 2] = bb
      frame[idx + 3] = ba
    }

    if (stageBackdrop) {
      const resolvedBackdrop = resolveSprite(stageBackdrop)
      if (resolvedBackdrop.visible) {
        renderSpriteInto(frame, resolvedBackdrop)
      }
    }

    for (let py = 0; py < HEIGHT; py++) {
      for (let px = 0; px < WIDTH; px++) {
        const idx = (py * WIDTH + px) * 4
        const a = this.penLayer[idx + 3]!
        if (a === 0) continue
        blendPixel(
          frame,
          px,
          py,
          this.penLayer[idx]!,
          this.penLayer[idx + 1]!,
          this.penLayer[idx + 2]!,
          a / 255,
        )
      }
    }

    const ordered = sprites
      .map((sprite) => resolveSprite(sprite))
      .filter((resolved) => resolved.visible)
      .sort((a, b) => a.layerOrder - b.layerOrder)

    for (const resolved of ordered) {
      renderSpriteInto(frame, resolved)
    }

    this.framebuffer = frame
    return { width: WIDTH, height: HEIGHT, rgba: frame }
  }

  isTouchingEdge(sprite: CompositorSprite): boolean {
    return SoftwareCompositor.isTouchingEdge(sprite)
  }

  static isTouchingEdge(sprite: CompositorSprite): boolean {
    const bounds = spriteBounds(resolveSprite(sprite))
    return bounds.minX <= 0 || bounds.maxX >= WIDTH || bounds.minY <= 0 || bounds.maxY >= HEIGHT
  }

  isTouchingSprite(a: CompositorSprite, b: CompositorSprite): boolean {
    return SoftwareCompositor.isTouchingSprite(a, b)
  }

  static isTouchingSprite(a: CompositorSprite, b: CompositorSprite): boolean {
    const ra = resolveSprite(a)
    const rb = resolveSprite(b)
    const ba = spriteBounds(ra)
    const bb = spriteBounds(rb)
    if (ba.maxX <= bb.minX || bb.maxX <= ba.minX || ba.maxY <= bb.minY || bb.maxY <= ba.minY) {
      return false
    }
    const x0 = Math.max(0, Math.floor(Math.max(ba.minX, bb.minX)))
    const x1 = Math.min(WIDTH - 1, Math.ceil(Math.min(ba.maxX, bb.maxX)) - 1)
    const y0 = Math.max(0, Math.floor(Math.max(ba.minY, bb.minY)))
    const y1 = Math.min(HEIGHT - 1, Math.ceil(Math.min(ba.maxY, bb.maxY)) - 1)
    for (let py = y0; py <= y1; py++) {
      for (let px = x0; px <= x1; px++) {
        if (sampleSprite(ra, px, py) && sampleSprite(rb, px, py)) return true
      }
    }
    return false
  }

  getFencedPosition(x: number, y: number, width: number, height: number): [number, number]
  getFencedPosition(sprite: CompositorSprite, x?: number, y?: number): [number, number]
  getFencedPosition(
    xOrSprite: number | CompositorSprite,
    yOrDesiredX?: number,
    widthOrDesiredY?: number,
    height?: number,
  ): [number, number] {
    return (SoftwareCompositor.getFencedPosition as (...args: unknown[]) => [number, number])(
      xOrSprite,
      yOrDesiredX,
      widthOrDesiredY,
      height,
    )
  }

  static getFencedPosition(x: number, y: number, width: number, height: number): [number, number]
  static getFencedPosition(sprite: CompositorSprite, x?: number, y?: number): [number, number]
  static getFencedPosition(
    xOrSprite: number | CompositorSprite,
    yOrDesiredX?: number,
    widthOrDesiredY?: number,
    height?: number,
  ): [number, number] {
    if (typeof xOrSprite === 'object') {
      const resolved = resolveSprite(xOrSprite)
      return SoftwareCompositor.fenceResolvedPosition(
        resolved,
        yOrDesiredX ?? xOrSprite.x,
        widthOrDesiredY ?? xOrSprite.y,
      )
    }
    const resolved = resolveSprite({
      x: 0,
      y: 0,
      width: widthOrDesiredY ?? 0,
      height: height ?? 0,
      size: 100,
      direction: 90,
      rotationStyle: "don't rotate",
    })
    return SoftwareCompositor.fenceResolvedPosition(
      resolved,
      xOrSprite,
      yOrDesiredX ?? 0,
    )
  }

  private static fenceResolvedPosition(
    resolved: ResolvedSprite,
    desiredX: number,
    desiredY: number,
  ): [number, number] {
    const currentX = Math.round(resolved.x)
    const currentY = Math.round(resolved.y)
    const aabb = scratchAABB({ ...resolved, x: currentX, y: currentY })
    const width = aabb.maxX - aabb.minX
    const height = aabb.maxY - aabb.minY
    const inset = Math.floor(Math.min(width, height) / 2)
    const dx = desiredX - currentX
    const dy = desiredY - currentY
    let x = desiredX
    let y = desiredY

    const sx = WIDTH / 2 - Math.min(15, inset)
    if (aabb.maxX + dx < -sx) {
      x = Math.ceil(currentX - (sx + aabb.maxX))
    } else if (aabb.minX + dx > sx) {
      x = Math.floor(currentX + (sx - aabb.minX))
    }

    const sy = HEIGHT / 2 - Math.min(15, inset)
    if (aabb.maxY + dy < -sy) {
      y = Math.ceil(currentY - (sy + aabb.maxY))
    } else if (aabb.minY + dy > sy) {
      y = Math.floor(currentY + (sy - aabb.minY))
    }
    return [x, y]
  }
}

export function isTouchingEdge(sprite: CompositorSprite): boolean {
  return SoftwareCompositor.isTouchingEdge(sprite)
}

export function isTouchingSprite(a: CompositorSprite, b: CompositorSprite): boolean {
  return SoftwareCompositor.isTouchingSprite(a, b)
}

export function getFencedPosition(
  x: number,
  y: number,
  width: number,
  height: number,
): [number, number]
export function getFencedPosition(sprite: CompositorSprite, x?: number, y?: number): [number, number]
export function getFencedPosition(
  xOrSprite: number | CompositorSprite,
  y?: number,
  width?: number,
  height?: number,
): [number, number] {
  const helper = new SoftwareCompositor()
  return (helper.getFencedPosition as (...args: unknown[]) => [number, number])(
    xOrSprite,
    y,
    width,
    height,
  )
}
