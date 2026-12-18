import { expect, test } from 'bun:test'
import { HostRuntime } from './host'
import type { CompiledScript } from '../compiler/codegen'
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

interface HostMemoryInternals {
  targets: unknown[]
  frames: Array<{ scriptIndex: number; slots: number[] }>
  handles: ScratchValue[]
  handleCompactionWatermark: number
  frameNew(scriptIndex: number): number
  spawnThread(script: CompiledScript, target: unknown): { frameId: number }
  compactHandlesIfNeeded(): void
  handleForValue(value: ScratchValue): number
  val(handle: number): ScratchValue
}

test('handle compaction preserves live procedure arguments and drops temporary values', () => {
  const project: Sb3Project = {
    targets: [target('Stage', true), target('Sprite1', false)],
    monitors: [],
    extensions: [],
    assets: new Map(),
  }
  const script: CompiledScript = {
    index: 0,
    exportName: 'script0',
    targetIndex: 1,
    targetName: 'Sprite1',
    hatOpcode: 'procedures_definition',
    blockId: 'procedure',
    isProcedure: true,
    warp: false,
    procCode: 'procedure %s',
    args: [{ name: 'arg', slot: 1, defaultValue: '' }],
    frameRefSlots: [],
  }
  const host = new HostRuntime(project, [script], [])
  const internals = host as unknown as HostMemoryInternals
  internals.handleCompactionWatermark = 4

  const thread = internals.spawnThread(script, internals.targets[1])
  const frame = internals.frames[thread.frameId - 1]!
  frame.slots[script.args[0]!.slot] = internals.handleForValue('live argument')

  const deadFrame = internals.frames[internals.frameNew(0) - 1]!
  deadFrame.slots[script.args[0]!.slot] = internals.handleForValue('dead procedure argument')
  internals.handleForValue('dead temporary')

  expect(internals.handles.length).toBeGreaterThanOrEqual(4)
  internals.compactHandlesIfNeeded()

  const remappedArgumentHandle = Math.trunc(frame.slots[script.args[0]!.slot]!)
  expect(internals.val(remappedArgumentHandle)).toBe('live argument')
  expect(internals.handles).not.toContain('dead temporary')
  expect(internals.handles).not.toContain('dead procedure argument')
})
