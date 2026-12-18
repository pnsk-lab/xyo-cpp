import { describe, expect, test } from 'bun:test'
import {
  HEIGHT,
  SoftwareCompositor,
  WIDTH,
  type CompositorCostume,
  type CompositorSprite,
} from './compositor'

function pixelAt(
  frame: { rgba: Uint8ClampedArray },
  scratchX: number,
  scratchY: number,
): [number, number, number, number] {
  const canvasX = 240 + scratchX
  const canvasY = 180 - scratchY
  const idx = (canvasY * WIDTH + canvasX) * 4
  return [
    frame.rgba[idx] ?? -1,
    frame.rgba[idx + 1] ?? -1,
    frame.rgba[idx + 2] ?? -1,
    frame.rgba[idx + 3] ?? -1,
  ]
}

function penPixelAt(
  compositor: SoftwareCompositor,
  scratchX: number,
  scratchY: number,
): [number, number, number, number] {
  return pixelAt({ rgba: compositor.penLayer }, scratchX, scratchY)
}

function solidCostume(
  width: number,
  height: number,
  rgba: [number, number, number, number],
): CompositorCostume {
  const pixels = new Uint8ClampedArray(width * height * 4)
  for (let i = 0; i < width * height; i++) pixels.set(rgba, i * 4)
  return { width, height, rgba: pixels }
}

function leftRightCostume(): CompositorCostume {
  const pixels = new Uint8ClampedArray(4 * 2 * 4)
  for (let y = 0; y < 2; y++) {
    for (let x = 0; x < 4; x++) {
      pixels.set(x < 2 ? [255, 0, 0, 255] : [0, 0, 255, 255], (y * 4 + x) * 4)
    }
  }
  return { width: 4, height: 2, rgba: pixels }
}

describe('constants and frame shape', () => {
  test('exposes 480x360 and a zeroed pen layer', () => {
    expect(WIDTH).toBe(480)
    expect(HEIGHT).toBe(360)
    expect(SoftwareCompositor.WIDTH).toBe(480)
    expect(SoftwareCompositor.HEIGHT).toBe(360)
    const compositor = new SoftwareCompositor()
    expect(compositor.penLayer).toHaveLength(480 * 360 * 4)
    expect(compositor.penLayer.every((value) => value === 0)).toBe(true)
  })

  test('compose returns a fresh white frame by default', () => {
    const compositor = new SoftwareCompositor()
    const first = compositor.compose()
    expect(first.width).toBe(480)
    expect(first.height).toBe(360)
    expect(first.rgba).toHaveLength(480 * 360 * 4)
    expect(pixelAt(first, 0, 0)).toEqual([255, 255, 255, 255])
    const second = compositor.compose()
    expect(second.rgba).not.toBe(first.rgba)
  })

  test('compose fills the stage background color', () => {
    const compositor = new SoftwareCompositor()
    const frame = compositor.compose([10, 20, 30, 255], [])
    expect(pixelAt(frame, -100, 50)).toEqual([10, 20, 30, 255])
    expect(pixelAt(frame, 239, -179)).toEqual([10, 20, 30, 255])
  })
})

describe('pen layer', () => {
  test('penPoint draws a filled circle at the Scratch position', () => {
    const compositor = new SoftwareCompositor()
    compositor.penPoint(0, 0, 1, [255, 0, 0, 255])
    expect(penPixelAt(compositor, 0, 1)).toEqual([255, 0, 0, 255])
    expect(penPixelAt(compositor, 5, 5)).toEqual([0, 0, 0, 0])

    compositor.penPoint(10, -20, 1, [0, 0, 255, 255])
    expect(penPixelAt(compositor, 10, -19)).toEqual([0, 0, 255, 255])
    expect(penPixelAt(compositor, 10, 20)).toEqual([0, 0, 0, 0])
  })

  test('penPoint diameter expands the circle with antialiased edges', () => {
    const compositor = new SoftwareCompositor()
    compositor.penPoint(0, 0, 3, [255, 0, 0, 255])
    expect(penPixelAt(compositor, 0, 1)[3]).toBe(255)
    expect(penPixelAt(compositor, 1, 1)[3]).toBe(255)
    expect(penPixelAt(compositor, 0, 2)[3]).toBe(255)
    expect(penPixelAt(compositor, 1, 0)[3]).toBeGreaterThan(0)
    expect(penPixelAt(compositor, 1, 0)[3]).toBeLessThan(255)
    expect(penPixelAt(compositor, 2, 1)[3]).toBe(0)
  })

  test('penLine draws a thick segment with round caps', () => {
    const compositor = new SoftwareCompositor()
    compositor.penLine(-10, 0, 10, 0, 3, [255, 0, 0, 255])
    expect(penPixelAt(compositor, 0, 0)).toEqual([255, 0, 0, 255])
    expect(penPixelAt(compositor, 0, 1)[3]).toBe(255)
    expect(penPixelAt(compositor, 0, 2)[3]).toBe(255)
    expect(penPixelAt(compositor, 0, -1)[3]).toBe(0)
    expect(penPixelAt(compositor, 11, 1)[3]).toBe(255)
    expect(penPixelAt(compositor, -11, 1)[3]).toBe(255)
    expect(penPixelAt(compositor, 11, 0)[3]).toBeGreaterThan(0)
    expect(penPixelAt(compositor, 11, 0)[3]).toBeLessThan(255)
    expect(penPixelAt(compositor, 12, 1)[3]).toBe(0)
  })

  test('penLine maps Scratch y upwards', () => {
    const compositor = new SoftwareCompositor()
    compositor.penLine(0, 0, 0, 10, 1, [0, 200, 0, 255])
    expect(penPixelAt(compositor, 0, 5)).toEqual([0, 200, 0, 255])
    expect(penPixelAt(compositor, 0, -5)).toEqual([0, 0, 0, 0])
  })

  test('penClear erases the pen layer and composed pen marks', () => {
    const compositor = new SoftwareCompositor()
    compositor.penPoint(0, 0, 3, [255, 0, 0, 255])
    compositor.penClear()
    expect(compositor.penLayer.every((value) => value === 0)).toBe(true)
    const frame = compositor.compose([255, 255, 255, 255], [])
    expect(pixelAt(frame, 0, 0)).toEqual([255, 255, 255, 255])
  })

  test('pen marks alpha-blend over the backdrop', () => {
    const compositor = new SoftwareCompositor()
    compositor.penPoint(0, 0, 1, [255, 0, 0, 128])
    const frame = compositor.compose([255, 255, 255, 255], [])
    expect(pixelAt(frame, 0, 1)).toEqual([255, 127, 127, 255])
  })

  test('adjacent integer size-1 points tile seamlessly at full alpha', () => {
    const compositor = new SoftwareCompositor()
    for (let y = 0; y < 4; y++) {
      for (let x = 0; x < 4; x++) {
        compositor.penPoint(x, y, 1, [255, 0, 0, 255])
      }
    }
    for (let y = 0; y < 4; y++) {
      for (let x = 0; x < 4; x++) {
        const idx = ((179 - y) * WIDTH + 240 + x) * 4
        expect([
          compositor.penLayer[idx],
          compositor.penLayer[idx + 1],
          compositor.penLayer[idx + 2],
          compositor.penLayer[idx + 3],
        ]).toEqual([255, 0, 0, 255])
      }
    }
  })

  test('adjacent size-1 scanlines do not compound translucent alpha', () => {
    const compositor = new SoftwareCompositor()
    compositor.penLine(-10, 0, 10, 0, 1, [255, 0, 0, 82])
    compositor.penLine(-10, 1, 10, 1, 1, [255, 0, 0, 82])
    expect(penPixelAt(compositor, 0, 1)).toEqual([255, 0, 0, 82])
    expect(penPixelAt(compositor, 0, 2)).toEqual([255, 0, 0, 82])
  })

  test('penStamp stamps a sprite onto the pen layer', () => {
    const compositor = new SoftwareCompositor()
    const sprite: CompositorSprite = {
      x: 20,
      y: 10,
      costume: solidCostume(3, 3, [0, 180, 0, 255]),
    }
    compositor.penStamp(sprite)
    expect(penPixelAt(compositor, 20, 10)).toEqual([0, 180, 0, 255])
    const frame = compositor.compose([255, 255, 255, 255], [])
    expect(pixelAt(frame, 20, 10)).toEqual([0, 180, 0, 255])
    expect(pixelAt(frame, 0, 0)).toEqual([255, 255, 255, 255])
  })
})

describe('sprite composition', () => {
  test('renders a costume buffer at the Scratch position', () => {
    const compositor = new SoftwareCompositor()
    const frame = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 100, y: 50, costume: solidCostume(3, 3, [255, 0, 0, 255]) }],
    )
    expect(pixelAt(frame, 100, 50)).toEqual([255, 0, 0, 255])
    expect(pixelAt(frame, 99, 51)).toEqual([255, 0, 0, 255])
    expect(pixelAt(frame, 0, 0)).toEqual([255, 255, 255, 255])
  })

  test('falls back to a bounding-box fill without a pixel buffer', () => {
    const compositor = new SoftwareCompositor()
    const frame = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, width: 3, height: 3, color: [0, 200, 0, 255] }],
    )
    expect(pixelAt(frame, 0, 0)).toEqual([0, 200, 0, 255])

    const defaulted = compositor.compose(
      [255, 255, 255, 255],
      [{ x: -50, y: -30, width: 3, height: 3 }],
    )
    expect(pixelAt(defaulted, -50, -30)).toEqual([255, 0, 0, 255])
  })

  test('skips invisible sprites', () => {
    const compositor = new SoftwareCompositor()
    const frame = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, visible: false, costume: solidCostume(3, 3, [255, 0, 0, 255]) }],
    )
    expect(pixelAt(frame, 0, 0)).toEqual([255, 255, 255, 255])
  })

  test('sorts by layerOrder back to front regardless of input order', () => {
    const compositor = new SoftwareCompositor()
    const redFront: CompositorSprite = {
      x: 0,
      y: 0,
      layerOrder: 2,
      costume: solidCostume(3, 3, [255, 0, 0, 255]),
    }
    const blueBack: CompositorSprite = {
      x: 0,
      y: 0,
      layerOrder: 1,
      costume: solidCostume(3, 3, [0, 0, 255, 255]),
    }
    const frame = compositor.compose([255, 255, 255, 255], [redFront, blueBack])
    expect(pixelAt(frame, 0, 0)).toEqual([255, 0, 0, 255])

    const swapped = compositor.compose(
      [255, 255, 255, 255],
      [
        { ...redFront, layerOrder: 1 },
        { ...blueBack, layerOrder: 2 },
      ],
    )
    expect(pixelAt(swapped, 0, 0)).toEqual([0, 0, 255, 255])
  })

  test('pen layer draws below sprites', () => {
    const compositor = new SoftwareCompositor()
    compositor.penPoint(0, 0, 3, [255, 0, 0, 255])
    const frame = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, costume: solidCostume(3, 3, [0, 0, 255, 255]) }],
    )
    expect(pixelAt(frame, 0, 0)).toEqual([0, 0, 255, 255])
  })

  test('pen layer draws above stage backdrop and below sprites', () => {
    const compositor = new SoftwareCompositor()
    compositor.penPoint(0, 0, 7, [255, 0, 0, 255])
    const backdrop: CompositorSprite = {
      x: 0,
      y: 0,
      layerOrder: 0,
      costume: solidCostume(480, 360, [255, 240, 235, 255]),
    }
    const sprite: CompositorSprite = {
      x: 0,
      y: 0,
      layerOrder: 1,
      costume: solidCostume(3, 3, [0, 0, 255, 255]),
    }
    const frame = compositor.compose([255, 255, 255, 255], [sprite], backdrop)
    // Center (0, 0): sprite on top of pen
    expect(pixelAt(frame, 0, 0)).toEqual([0, 0, 255, 255])
    // Adjacent (2, 0): pen on top of backdrop
    expect(pixelAt(frame, 2, 0)).toEqual([255, 0, 0, 255])
    // Outside pen (20, 0): rasterized stage backdrop visible
    expect(pixelAt(frame, 20, 0)).toEqual([255, 240, 235, 255])
  })

  test('ghost fades sprite alpha', () => {
    const compositor = new SoftwareCompositor()
    const costume = solidCostume(3, 3, [255, 0, 0, 255])
    const half = compositor.compose([255, 255, 255, 255], [{ x: 0, y: 0, costume, ghost: 50 }])
    expect(pixelAt(half, 0, 0)).toEqual([255, 128, 128, 255])
    const gone = compositor.compose([255, 255, 255, 255], [{ x: 0, y: 0, costume, ghost: 100 }])
    expect(pixelAt(gone, 0, 0)).toEqual([255, 255, 255, 255])
    const clamped = compositor.compose([255, 255, 255, 255], [{ x: 0, y: 0, costume, ghost: 200 }])
    expect(pixelAt(clamped, 0, 0)).toEqual([255, 255, 255, 255])
  })

  test('brightness moves colors toward white or black and clamps', () => {
    const compositor = new SoftwareCompositor()
    const white = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, costume: solidCostume(3, 3, [255, 0, 0, 255]), brightness: 50 }],
    )
    expect(pixelAt(white, 0, 0)).toEqual([255, 128, 128, 255])

    const black = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, costume: solidCostume(3, 3, [100, 100, 100, 255]), brightness: -100 }],
    )
    expect(pixelAt(black, 0, 0)).toEqual([0, 0, 0, 255])

    const clamped = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, costume: solidCostume(3, 3, [100, 100, 100, 255]), brightness: 200 }],
    )
    expect(pixelAt(clamped, 0, 0)).toEqual([255, 255, 255, 255])
  })

  test('size scales the costume', () => {
    const compositor = new SoftwareCompositor()
    const costume = solidCostume(2, 2, [255, 0, 0, 255])
    const normal = compositor.compose([255, 255, 255, 255], [{ x: 0, y: 0, costume }])
    expect(pixelAt(normal, 1, 0)).toEqual([255, 255, 255, 255])
    const big = compositor.compose([255, 255, 255, 255], [{ x: 0, y: 0, size: 200, costume }])
    expect(pixelAt(big, 1, 1)).toEqual([255, 0, 0, 255])
    expect(pixelAt(big, -1, -1)).toEqual([255, 0, 0, 255])
  })

  test('bitmapResolution scales texture size and rotation center into stage units', () => {
    const compositor = new SoftwareCompositor()
    const costume: CompositorCostume = {
      ...solidCostume(4, 2, [255, 0, 0, 255]),
      bitmapResolution: 2,
      rotationCenterX: 2,
      rotationCenterY: 1,
    }
    const frame = compositor.compose([255, 255, 255, 255], [{ x: 0, y: 0, costume }])
    expect(pixelAt(frame, -1, 0)).toEqual([255, 0, 0, 255])
    expect(pixelAt(frame, 0, 0)).toEqual([255, 0, 0, 255])
    expect(pixelAt(frame, 1, 0)).toEqual([255, 255, 255, 255])
    expect(pixelAt(frame, -1, 1)).toEqual([255, 255, 255, 255])
    expect(pixelAt(frame, -1, -1)).toEqual([255, 255, 255, 255])
  })

  test('all around rotation follows direction with 90 as drawn', () => {
    const compositor = new SoftwareCompositor()
    const costume = leftRightCostume()
    const right = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, direction: 90, rotationStyle: 'all around', costume }],
    )
    expect(pixelAt(right, -1, 0)).toEqual([255, 0, 0, 255])
    expect(pixelAt(right, 1, 0)).toEqual([0, 0, 255, 255])

    const down = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, direction: 180, rotationStyle: 'all around', costume }],
    )
    expect(pixelAt(down, 0, 1)).toEqual([255, 0, 0, 255])
    expect(pixelAt(down, 0, -1)).toEqual([0, 0, 255, 255])
  })

  test('left-right rotation flips only when facing left', () => {
    const compositor = new SoftwareCompositor()
    const costume = leftRightCostume()
    const facingRight = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, direction: 90, rotationStyle: 'left-right', costume }],
    )
    expect(pixelAt(facingRight, -1, 0)).toEqual([255, 0, 0, 255])
    expect(pixelAt(facingRight, 1, 0)).toEqual([0, 0, 255, 255])

    const facingLeft = compositor.compose(
      [255, 255, 255, 255],
      [{ x: 0, y: 0, direction: -90, rotationStyle: 'left-right', costume }],
    )
    expect(pixelAt(facingLeft, -1, 0)).toEqual([0, 0, 255, 255])
    expect(pixelAt(facingLeft, 1, 0)).toEqual([255, 0, 0, 255])
  })

  test("don't rotate ignores direction", () => {
    const compositor = new SoftwareCompositor()
    const costume = leftRightCostume()
    for (const direction of [-90, 180]) {
      const frame = compositor.compose(
        [255, 255, 255, 255],
        [{ x: 0, y: 0, direction, rotationStyle: "don't rotate", costume }],
      )
      expect(pixelAt(frame, -1, 0)).toEqual([255, 0, 0, 255])
      expect(pixelAt(frame, 1, 0)).toEqual([0, 0, 255, 255])
    }
  })
})

describe('hit testing', () => {
  test('isTouchingEdge detects sprites reaching the stage bounds', () => {
    const compositor = new SoftwareCompositor()
    expect(compositor.isTouchingEdge({ x: 0, y: 0, width: 10, height: 10 })).toBe(false)
    expect(compositor.isTouchingEdge({ x: 230, y: 0, width: 10, height: 10 })).toBe(false)
    expect(compositor.isTouchingEdge({ x: 240, y: 0, width: 10, height: 10 })).toBe(true)
    expect(compositor.isTouchingEdge({ x: 236, y: 0, width: 10, height: 10 })).toBe(true)
    expect(compositor.isTouchingEdge({ x: 0, y: 176, width: 10, height: 10 })).toBe(true)
    expect(compositor.isTouchingEdge({ x: -240, y: 0, width: 10, height: 10 })).toBe(true)
    expect(
      compositor.isTouchingEdge({ x: 0, y: 0, costume: solidCostume(10, 10, [255, 0, 0, 255]) }),
    ).toBe(false)
    expect(SoftwareCompositor.isTouchingEdge({ x: 0, y: -180, width: 4, height: 4 })).toBe(true)
  })

  test('isTouchingSprite detects overlapping bounding boxes', () => {
    const compositor = new SoftwareCompositor()
    const a: CompositorSprite = { x: 0, y: 0, width: 10, height: 10, color: [255, 0, 0, 255] }
    expect(compositor.isTouchingSprite(a, { x: 5, y: 0, width: 10, height: 10 })).toBe(true)
    expect(compositor.isTouchingSprite(a, { x: 50, y: 0, width: 10, height: 10 })).toBe(false)
    expect(compositor.isTouchingSprite(a, { x: 0, y: 50, width: 10, height: 10 })).toBe(false)
  })

  test('isTouchingSprite respects transparent costume pixels', () => {
    const compositor = new SoftwareCompositor()
    const solid = solidCostume(3, 3, [255, 0, 0, 255])
    const leftColumnOnly = new Uint8ClampedArray(3 * 3 * 4)
    for (let y = 0; y < 3; y++) leftColumnOnly.set([0, 0, 255, 255], y * 3 * 4)
    const middleColumnOnly = new Uint8ClampedArray(3 * 3 * 4)
    for (let y = 0; y < 3; y++) middleColumnOnly.set([0, 0, 255, 255], (y * 3 + 1) * 4)

    const base: CompositorSprite = { x: 0, y: 0, costume: solid }
    expect(
      compositor.isTouchingSprite(base, {
        x: 2,
        y: 0,
        costume: { width: 3, height: 3, rgba: leftColumnOnly },
      }),
    ).toBe(true)
    expect(
      compositor.isTouchingSprite(base, {
        x: 2,
        y: 0,
        costume: { width: 3, height: 3, rgba: middleColumnOnly },
      }),
    ).toBe(false)
  })

  test('getFencedPosition uses Scratch renderer fencing', () => {
    const compositor = new SoftwareCompositor()
    expect(compositor.getFencedPosition(300, -300, 20, 20)).toEqual([240, -180])
    expect(compositor.getFencedPosition(-300, 300, 20, 20)).toEqual([-240, 180])
    expect(compositor.getFencedPosition(10, 10, 20, 20)).toEqual([10, 10])
    expect(compositor.getFencedPosition(0, 0, 480, 360)).toEqual([0, 0])
    expect(compositor.getFencedPosition(0, 0, 600, 600)).toEqual([0, 0])
    expect(compositor.getFencedPosition(1000, -1000, 1, 1)).toEqual([240, -180])
    expect(compositor.getFencedPosition(-1000, 1000, 1, 1)).toEqual([-240, 180])
    expect(SoftwareCompositor.getFencedPosition(300, 0, 20, 20)).toEqual([240, 0])
  })

  test('getFencedPosition uses rotation-center-aware bounds', () => {
    const sprite: CompositorSprite = {
      x: 0,
      y: 0,
      direction: 90,
      rotationStyle: "don't rotate",
      costume: {
        width: 1,
        height: 1,
        logicalWidth: 1,
        logicalHeight: 1,
        bitmapResolution: 1,
        rotationCenterX: 0,
        rotationCenterY: 0,
      },
    }
    expect(SoftwareCompositor.getFencedPosition(sprite, 1000, 1000)).toEqual([240, 181])
    expect(SoftwareCompositor.getFencedPosition(sprite, -1000, -1000)).toEqual([-241, -180])
  })
})
