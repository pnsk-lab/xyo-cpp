import { Resvg as NodeResvg } from '@resvg/resvg-js'
import { decode as decodePngImage, toRGBA8 } from 'upng-js'
import type { Sb3Costume, Sb3Project } from '../sb3/types'
import { svgLogicalSize } from '../sb3/svg-size'

export interface RasterizedCostumeImage {
  width: number
  height: number
  logicalWidth: number
  logicalHeight: number
  rgba: Uint8ClampedArray
}

interface RenderedImageLike {
  readonly width: number
  readonly height: number
  readonly pixels: Uint8Array
}

interface ResvgInstanceLike {
  readonly width: number
  readonly height: number
  render(): RenderedImageLike
}

type ResvgConstructorLike = new (svg: Uint8Array, options?: unknown) => ResvgInstanceLike

function loadResvgConstructor(): ResvgConstructorLike | null {
  return (NodeResvg as unknown as ResvgConstructorLike | undefined) ?? null
}

function positiveBitmapResolution(value: number): number {
  return Number.isFinite(value) && value > 0 ? value : 1
}

function exactArrayBuffer(data: Uint8Array): ArrayBuffer {
  const copy = new Uint8Array(data.byteLength)
  copy.set(data)
  return copy.buffer
}

export function rasterizePng(
  pngBytes: Uint8Array,
  bitmapResolution = 1,
): RasterizedCostumeImage | null {
  try {
    const decoded = decodePngImage(exactArrayBuffer(pngBytes))
    const frame = toRGBA8(decoded)[0]
    if (!frame || decoded.width <= 0 || decoded.height <= 0) return null
    const rgba = new Uint8ClampedArray(frame)
    if (rgba.length < decoded.width * decoded.height * 4) return null
    const resolution = positiveBitmapResolution(bitmapResolution)
    return {
      width: decoded.width,
      height: decoded.height,
      logicalWidth: decoded.width / resolution,
      logicalHeight: decoded.height / resolution,
      rgba,
    }
  } catch {
    return null
  }
}

function unpremultiply(pixels: Uint8Array): Uint8ClampedArray {
  const rgba = new Uint8ClampedArray(pixels)
  for (let index = 0; index < rgba.length; index += 4) {
    const alpha = rgba[index + 3]!
    if (alpha === 0 || alpha === 255) continue
    rgba[index] = Math.min(255, Math.round((rgba[index]! * 255) / alpha))
    rgba[index + 1] = Math.min(255, Math.round((rgba[index + 1]! * 255) / alpha))
    rgba[index + 2] = Math.min(255, Math.round((rgba[index + 2]! * 255) / alpha))
  }
  return rgba
}

function transparentSvgImage(size: { width: number; height: number }): RasterizedCostumeImage {
  return {
    width: 1,
    height: 1,
    logicalWidth: Math.max(0, size.width),
    logicalHeight: Math.max(0, size.height),
    rgba: new Uint8ClampedArray(4),
  }
}

export function rasterizeSvgNode(svgBytes: Uint8Array): RasterizedCostumeImage | null {
  const logicalSize = svgLogicalSize(svgBytes)
  if (logicalSize && (logicalSize.width <= 0 || logicalSize.height <= 0)) {
    return transparentSvgImage({ width: 0, height: 0 })
  }
  const Resvg = loadResvgConstructor()
  if (!Resvg) return null
  try {
    const resvg = new Resvg(svgBytes, { font: { loadSystemFonts: false } })
    const rendered = resvg.render()
    if (rendered.width <= 0 || rendered.height <= 0) return null
    if (rendered.pixels.length < rendered.width * rendered.height * 4) return null
    return {
      width: rendered.width,
      height: rendered.height,
      logicalWidth: logicalSize?.width ?? resvg.width,
      logicalHeight: logicalSize?.height ?? resvg.height,
      rgba: unpremultiply(rendered.pixels),
    }
  } catch {
    return null
  }
}

function browserImageConstructorAvailable(): boolean {
  return (
    typeof Image === 'function' &&
    typeof document !== 'undefined' &&
    typeof URL !== 'undefined' &&
    typeof Blob !== 'undefined'
  )
}

export async function rasterizeSvgBrowser(
  svgBytes: Uint8Array,
): Promise<RasterizedCostumeImage | null> {
  const logicalSize = svgLogicalSize(svgBytes)
  if (logicalSize && (logicalSize.width <= 0 || logicalSize.height <= 0)) {
    return transparentSvgImage({ width: 0, height: 0 })
  }
  if (!browserImageConstructorAvailable()) return null

  const bytes = new Uint8Array(svgBytes.byteLength)
  bytes.set(svgBytes)
  const url = URL.createObjectURL(new Blob([bytes], { type: 'image/svg+xml' }))
  try {
    const image = await new Promise<HTMLImageElement>((resolve, reject) => {
      const element = new Image()
      element.onload = () => resolve(element)
      element.onerror = () => reject(new Error('Could not decode SVG costume'))
      element.src = url
    })
    const naturalWidth = image.naturalWidth || logicalSize?.width || 0
    const naturalHeight = image.naturalHeight || logicalSize?.height || 0
    if (naturalWidth <= 0 || naturalHeight <= 0) {
      return transparentSvgImage({ width: 0, height: 0 })
    }
    const width = Math.max(1, Math.ceil(naturalWidth))
    const height = Math.max(1, Math.ceil(naturalHeight))
    const canvas = document.createElement('canvas')
    canvas.width = width
    canvas.height = height
    const context = canvas.getContext('2d', { willReadFrequently: true })
    if (!context) return null
    context.clearRect(0, 0, width, height)
    context.drawImage(image, 0, 0)
    const pixels = context.getImageData(0, 0, width, height)
    return {
      width,
      height,
      logicalWidth: logicalSize?.width ?? naturalWidth,
      logicalHeight: logicalSize?.height ?? naturalHeight,
      rgba: pixels.data,
    }
  } catch {
    return null
  } finally {
    URL.revokeObjectURL(url)
  }
}

function hasRasterPixels(costume: Sb3Costume): boolean {
  return (
    costume.rgba !== undefined &&
    costume.pixelWidth !== undefined &&
    costume.pixelHeight !== undefined &&
    costume.rgba.length >= costume.pixelWidth * costume.pixelHeight * 4
  )
}

function attachRaster(costume: Sb3Costume, raster: RasterizedCostumeImage): void {
  costume.rgba = raster.rgba
  costume.pixelWidth = raster.width
  costume.pixelHeight = raster.height
  costume.width = raster.width
  costume.height = raster.height
  costume.logicalWidth = raster.logicalWidth
  costume.logicalHeight = raster.logicalHeight
}

function rasterCacheKey(costume: Sb3Costume): string | null {
  const key = costume.md5ext || costume.assetId
  return key ? `${costume.dataFormat}:${costume.bitmapResolution}:${key}` : null
}

function rasterizeCostumeSync(costume: Sb3Costume): RasterizedCostumeImage | null {
  if (!costume.data) return null
  const format = costume.dataFormat.toLowerCase()
  if (format === 'png') return rasterizePng(costume.data, costume.bitmapResolution)
  if (format === 'svg') return rasterizeSvgNode(costume.data)
  return null
}

async function rasterizeBitmapBrowser(
  data: Uint8Array,
  mimeType: string,
  bitmapResolution: number,
): Promise<RasterizedCostumeImage | null> {
  if (typeof createImageBitmap !== 'function' || typeof document === 'undefined') return null
  try {
    const bytes = new Uint8Array(data.byteLength)
    bytes.set(data)
    const bitmap = await createImageBitmap(new Blob([bytes], { type: mimeType }))
    try {
      const width = bitmap.width
      const height = bitmap.height
      if (width <= 0 || height <= 0) return null
      const canvas = document.createElement('canvas')
      canvas.width = width
      canvas.height = height
      const context = canvas.getContext('2d', { willReadFrequently: true })
      if (!context) return null
      context.clearRect(0, 0, width, height)
      context.drawImage(bitmap, 0, 0)
      const pixels = context.getImageData(0, 0, width, height)
      const resolution =
        Number.isFinite(bitmapResolution) && bitmapResolution > 0 ? bitmapResolution : 1
      return {
        width,
        height,
        logicalWidth: width / resolution,
        logicalHeight: height / resolution,
        rgba: pixels.data,
      }
    } finally {
      bitmap.close()
    }
  } catch {
    return null
  }
}

async function rasterizeCostumeAsync(costume: Sb3Costume): Promise<RasterizedCostumeImage | null> {
  if (!costume.data) return null
  const format = costume.dataFormat.toLowerCase()
  if (format === 'png') {
    const browserBitmap = await rasterizeBitmapBrowser(
      costume.data,
      'image/png',
      costume.bitmapResolution,
    )
    if (browserBitmap) return browserBitmap
    return rasterizePng(costume.data, costume.bitmapResolution)
  }
  if (format === 'jpg' || format === 'jpeg') {
    return rasterizeBitmapBrowser(costume.data, 'image/jpeg', costume.bitmapResolution)
  }
  if (format === 'svg') {
    if (browserImageConstructorAvailable()) return rasterizeSvgBrowser(costume.data)
    return rasterizeSvgNode(costume.data)
  }
  return null
}

function eachCostume(project: Sb3Project, visit: (costume: Sb3Costume) => void): void {
  for (const target of project.targets) {
    for (const costume of target.costumes) visit(costume)
  }
}

export function rasterizeProjectCostumesSync(project: Sb3Project): void {
  const cache = new Map<string, RasterizedCostumeImage | null>()
  eachCostume(project, (costume) => {
    if (hasRasterPixels(costume) || !costume.data) return
    const key = rasterCacheKey(costume)
    let raster = key ? cache.get(key) : undefined
    if (raster === undefined) {
      raster = rasterizeCostumeSync(costume)
      if (key) cache.set(key, raster)
    }
    if (raster) attachRaster(costume, raster)
  })
}

export async function rasterizeProjectCostumes(project: Sb3Project): Promise<void> {
  const cache = new Map<string, Promise<RasterizedCostumeImage | null>>()
  const jobs: Promise<void>[] = []
  eachCostume(project, (costume) => {
    if (hasRasterPixels(costume) || !costume.data) return
    const key = rasterCacheKey(costume)
    let pending = key ? cache.get(key) : undefined
    if (!pending) {
      pending = rasterizeCostumeAsync(costume)
      if (key) cache.set(key, pending)
    }
    jobs.push(
      pending.then((raster) => {
        if (raster) attachRaster(costume, raster)
      }),
    )
  })
  await Promise.all(jobs)
}
