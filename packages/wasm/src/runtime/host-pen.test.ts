import { describe, expect, test } from 'bun:test'
import { HostRuntime } from './host'
import { WIDTH } from './compositor'
import type { ScratchValue } from './cast'
import type { Sb3Project, Sb3Target } from '../sb3/types'

function target(name: string, isStage: boolean): Sb3Target {
  return {
    name,
    isStage,
    variables: {},
    lists: {},
    broadcasts: {},
    blocks: {},
    currentCostume: 0,
    costumes: [],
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

interface HostTestInternals {
  targets: Array<{
    penRgba: [number, number, number, number]
    penHsv: [number, number, number, number]
  }>
  currentTarget: unknown
  handleForValue(value: ScratchValue): number
}

function makeHost(): { host: HostRuntime; internals: HostTestInternals } {
  const project: Sb3Project = {
    targets: [target('Stage', true), target('Sprite1', false)],
    monitors: [],
    extensions: ['pen'],
    assets: new Map(),
  }
  const host = new HostRuntime(project, [], [])
  const internals = host as unknown as HostTestInternals
  internals.currentTarget = internals.targets[1]
  return { host, internals }
}

function penCenterAlpha(host: HostRuntime): number {
  const idx = (179 * WIDTH + 240) * 4 + 3
  return host.compositor.penLayer[idx] ?? -1
}

describe('pen color transparency', () => {
  test('set transparency color parameter produces a translucent pen stroke', () => {
    const { host, internals } = makeHost()
    host.imports.setPenColorH!(internals.handleForValue('#0000ff'))
    host.imports.setPenColorParamH!(
      internals.handleForValue('transparency'),
      internals.handleForValue(68),
    )

    const sprite = internals.targets[1]!
    expect(sprite.penHsv[3]).toBe(68)
    expect(sprite.penRgba[3]).toBeCloseTo(81.6, 10)

    host.imports.penUpDownI!(1)
    expect(penCenterAlpha(host)).toBe(82)
  })

  test('32-bit ARGB set pen color uses the alpha byte', () => {
    const { host, internals } = makeHost()
    host.imports.setPenColorH!(internals.handleForValue(0x80ff0000))

    const sprite = internals.targets[1]!
    expect(sprite.penRgba).toEqual([255, 0, 0, 128])
    expect(sprite.penHsv[3]).toBeCloseTo(100 * (1 - 128 / 255), 10)

    host.imports.penUpDownI!(1)
    expect(penCenterAlpha(host)).toBe(128)
  })

  test('zero alpha byte in numeric colors resets transparency to opaque', () => {
    const { host, internals } = makeHost()
    host.imports.setPenColorParamH!(
      internals.handleForValue('transparency'),
      internals.handleForValue(68),
    )
    host.imports.setPenColorH!(internals.handleForValue(0x00ff0000))
    expect(internals.targets[1]!.penRgba).toEqual([255, 0, 0, 255])
    expect(internals.targets[1]!.penHsv[3]).toBe(0)
  })

  test('hex colors parse opaque RGB and translucent RGBA forms', () => {
    const { host, internals } = makeHost()
    host.imports.setPenColorParamH!(
      internals.handleForValue('transparency'),
      internals.handleForValue(68),
    )
    host.imports.setPenColorH!(internals.handleForValue('#ff0000'))
    expect(internals.targets[1]!.penRgba).toEqual([255, 0, 0, 255])
    expect(internals.targets[1]!.penHsv[3]).toBe(0)

    host.imports.setPenColorH!(internals.handleForValue('#ff000080'))
    expect(internals.targets[1]!.penRgba).toEqual([255, 0, 0, 128])
    expect(internals.targets[1]!.penHsv[3]).toBeCloseTo(100 * (1 - 128 / 255), 10)
  })

  test('composed frame renders pen strokes above rasterized stage backdrop', () => {
    const { host, internals } = makeHost()
    const stageBackdrop = new Uint8ClampedArray(480 * 360 * 4)
    for (let i = 0; i < 480 * 360; i++) {
      stageBackdrop[i * 4] = 255
      stageBackdrop[i * 4 + 1] = 240
      stageBackdrop[i * 4 + 2] = 235
      stageBackdrop[i * 4 + 3] = 255
    }
    const stageTarget = (
      host as unknown as {
        project: { targets: Array<{ costumes: Array<Record<string, unknown>> }> }
      }
    ).project.targets[0]!
    stageTarget.costumes = [
      {
        name: 'backdrop1',
        assetId: 'stage-bg',
        dataFormat: 'svg',
        md5ext: 'stage-bg.svg',
        rotationCenterX: 240,
        rotationCenterY: 180,
        bitmapResolution: 1,
        width: 480,
        height: 360,
        rgba: stageBackdrop,
      },
    ]
    internals.targets[1]!.visible = false
    host.imports.setPenSizeToH!(internals.handleForValue(6))
    host.imports.setPenColorH!(internals.handleForValue('#00ff00'))
    host.imports.penUpDownI!(1)

    const frame = host.compose()
    const centerIdx = (180 * 480 + 240) * 4
    expect([
      frame.rgba[centerIdx],
      frame.rgba[centerIdx + 1],
      frame.rgba[centerIdx + 2],
      frame.rgba[centerIdx + 3],
    ]).toEqual([0, 255, 0, 255])

    const bgIdx = (10 * 480 + 10) * 4
    expect([
      frame.rgba[bgIdx],
      frame.rgba[bgIdx + 1],
      frame.rgba[bgIdx + 2],
      frame.rgba[bgIdx + 3],
    ]).toEqual([255, 240, 235, 255])
  })
})
