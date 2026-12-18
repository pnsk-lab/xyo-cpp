import { describe, expect, test } from 'bun:test'
import { zipSync } from 'fflate'
import { compileSb3, compileSb3Async } from './codegen'
import { rasterizeSvgNode } from './costume-rasterizer'

const PNG_2X1_RED_GREEN =
  'iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAADklEQVR4nGP4z8DwHwQBEPgD/U6VwW8AAAAASUVORK5CYII='

function bytesFromBase64(value: string): Uint8Array {
  return Uint8Array.from(atob(value), (char) => char.charCodeAt(0))
}

function target(
  name: string,
  isStage: boolean,
  costumes: Record<string, unknown>[],
): Record<string, unknown> {
  return {
    name,
    isStage,
    variables: {},
    lists: {},
    broadcasts: {},
    blocks: {},
    currentCostume: 0,
    costumes,
    sounds: [],
    volume: 100,
    layerOrder: isStage ? 0 : 1,
    visible: true,
    x: 0,
    y: 0,
    size: 100,
    direction: 90,
    draggable: false,
    rotationStyle: 'all around',
  }
}

function projectZip(): Uint8Array {
  const png = bytesFromBase64(PNG_2X1_RED_GREEN)
  const svg = new TextEncoder().encode(
    '<svg xmlns="http://www.w3.org/2000/svg" width="10.5" height="20" viewBox="0 0 10.5 20"><rect width="10.5" height="20" fill="#0000ff"/></svg>',
  )
  const project = {
    targets: [
      target('Stage', true, [
        {
          name: 'backdrop1',
          assetId: 'bitmap',
          md5ext: 'bitmap.png',
          dataFormat: 'png',
          bitmapResolution: 2,
          rotationCenterX: 1,
          rotationCenterY: 0.5,
        },
      ]),
      target('Sprite1', false, [
        {
          name: 'vector',
          assetId: 'vector',
          md5ext: 'vector.svg',
          dataFormat: 'svg',
          bitmapResolution: 1,
          rotationCenterX: 5.25,
          rotationCenterY: 10,
        },
      ]),
    ],
    monitors: [],
    extensions: [],
  }
  return zipSync({
    'project.json': new TextEncoder().encode(JSON.stringify(project)),
    'bitmap.png': png,
    'vector.svg': svg,
  })
}

describe('compile-time costume rasterization', () => {
  test('compileSb3 synchronously rasterizes PNG and SVG costumes', () => {
    const compiled = compileSb3(projectZip())
    const png = compiled.project.targets[0]!.costumes[0]!
    expect(png.width).toBe(2)
    expect(png.height).toBe(1)
    expect(png.pixelWidth).toBe(2)
    expect(png.pixelHeight).toBe(1)
    expect(png.logicalWidth).toBe(1)
    expect(png.logicalHeight).toBe(0.5)
    expect(png.bitmapResolution).toBe(2)
    expect([...png.rgba!]).toEqual([255, 0, 0, 255, 0, 255, 0, 255])

    const svg = compiled.project.targets[1]!.costumes[0]!
    expect(svg.width).toBe(11)
    expect(svg.height).toBe(20)
    expect(svg.pixelWidth).toBe(11)
    expect(svg.pixelHeight).toBe(20)
    expect(svg.logicalWidth).toBe(10.5)
    expect(svg.logicalHeight).toBe(20)
    expect(svg.rotationCenterX).toBe(5.25)
    expect(svg.rotationCenterY).toBe(10)
    expect(svg.rgba).toBeInstanceOf(Uint8ClampedArray)
    expect(svg.rgba!.length).toBe(11 * 20 * 4)
    expect([svg.rgba![0], svg.rgba![1], svg.rgba![2], svg.rgba![3]]).toEqual([0, 0, 255, 255])
  })

  test('node SVG rasterization converts premultiplied pixels back to straight alpha', () => {
    const svg = new TextEncoder().encode(
      '<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"><rect width="1" height="1" fill="red" fill-opacity="0.5"/></svg>',
    )
    const raster = rasterizeSvgNode(svg)
    expect(raster).not.toBeNull()
    expect([...raster!.rgba]).toEqual([255, 0, 0, 128])
  })

  test('compileSb3Async returns the same pre-rasterized compiled project shape', async () => {
    const compiled = await compileSb3Async(projectZip())
    const png = compiled.project.targets[0]!.costumes[0]!
    const svg = compiled.project.targets[1]!.costumes[0]!
    expect(png.rgba!.length).toBe(2 * 1 * 4)
    expect(png.logicalWidth).toBe(1)
    expect(svg.rgba!.length).toBe(11 * 20 * 4)
    expect(svg.logicalWidth).toBe(10.5)
    expect(WebAssembly.validate(compiled.wasmBytes)).toBe(true)
  })
})
