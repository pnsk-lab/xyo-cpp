export interface PlaygroundSample {
  id: string
  name: string
  description: string
  project: Record<string, unknown>
}

type InputMap = Record<string, unknown[]>
type FieldMap = Record<string, unknown[]>

interface BlockDef {
  id: string
  opcode: string
  next: string | null
  parent: string | null
  inputs: InputMap
  fields: FieldMap
  shadow: boolean
  topLevel: boolean
}

interface BlockOptions {
  inputs?: InputMap
  fields?: FieldMap
  shadow?: boolean
  topLevel?: boolean
}

function numberInput(value: number): unknown[] {
  return [1, [4, String(value)]]
}

function textInput(value: string): unknown[] {
  return [1, [10, value]]
}

function blockInput(id: string): unknown[] {
  return [1, id]
}

function substackInput(id: string): unknown[] {
  return [2, id]
}

function block(id: string, opcode: string, options: BlockOptions = {}): BlockDef {
  return {
    id,
    opcode,
    next: null,
    parent: null,
    inputs: options.inputs ?? {},
    fields: options.fields ?? {},
    shadow: options.shadow ?? false,
    topLevel: options.topLevel ?? false,
  }
}

function chain(...defs: BlockDef[]): BlockDef[] {
  defs.forEach((def, index) => {
    def.next = defs[index + 1]?.id ?? null
  })
  return defs
}

function variableReporter(id: string, name: string, variableId: string): BlockDef {
  return block(id, 'data_variable', {
    fields: { VARIABLE: [name, variableId] },
  })
}

function assembleBlocks(
  chains: BlockDef[][],
  expressions: BlockDef[] = [],
): Record<string, unknown> {
  const blocks: Record<string, unknown> = {}
  for (const def of [...chains.flat(), ...expressions]) {
    if (def.id in blocks) throw new Error(`Duplicate sample block id: ${def.id}`)
    blocks[def.id] = {
      opcode: def.opcode,
      next: def.next,
      parent: def.parent,
      inputs: def.inputs,
      fields: def.fields,
      shadow: def.shadow,
      topLevel: def.topLevel,
    }
  }
  return blocks
}

function costume(name: string, width: number, height: number): Record<string, unknown> {
  return {
    name,
    assetId: '',
    md5ext: '',
    dataFormat: 'png',
    bitmapResolution: 1,
    rotationCenterX: width / 2,
    rotationCenterY: height / 2,
  }
}

function projectWithSprite(
  spriteBlocks: Record<string, unknown>,
  stageVariables: Record<string, unknown>,
  broadcasts: Record<string, string> = {},
): Record<string, unknown> {
  return {
    targets: [
      {
        name: 'Stage',
        isStage: true,
        variables: stageVariables,
        lists: {},
        broadcasts,
        blocks: {},
        currentCostume: 0,
        costumes: [costume('backdrop1', 480, 360)],
        sounds: [],
        volume: 100,
        layerOrder: 0,
        visible: true,
        x: 0,
        y: 0,
        size: 100,
        direction: 90,
        draggable: false,
        rotationStyle: 'all around',
      },
      {
        name: 'Sprite1',
        isStage: false,
        variables: {},
        lists: {},
        broadcasts: {},
        blocks: spriteBlocks,
        currentCostume: 0,
        costumes: [costume('costume1', 64, 64)],
        sounds: [],
        volume: 100,
        layerOrder: 1,
        visible: true,
        x: 0,
        y: 0,
        size: 55,
        direction: 90,
        draggable: false,
        rotationStyle: 'all around',
      },
    ],
    monitors: [],
    extensions: ['pen'],
    meta: { semver: '3.0.0', vm: 'scratch2wasm-playground' },
  }
}

function penSpiralProject(): Record<string, unknown> {
  const variableId = 'var-distance'
  const main = chain(
    block('ps-flag', 'event_whenflagclicked', { topLevel: true }),
    block('ps-clear', 'pen_clear'),
    block('ps-size', 'pen_setPenSizeTo', { inputs: { SIZE: numberInput(2) } }),
    block('ps-color', 'pen_setPenColorParamTo', {
      inputs: { VALUE: numberInput(210) },
      fields: { COLOR_PARAM: ['color'] },
    }),
    block('ps-goto', 'motion_gotoxy', {
      inputs: { X: numberInput(0), Y: numberInput(0) },
    }),
    block('ps-reset-initial', 'data_setvariableto', {
      inputs: { VALUE: numberInput(0.45) },
      fields: { VARIABLE: ['distance', variableId] },
    }),
    block('ps-down', 'pen_penDown'),
    block('ps-forever', 'control_forever', {
      inputs: { SUBSTACK: substackInput('ps-move') },
    }),
  )
  const loop = chain(
    block('ps-move', 'motion_movesteps', {
      inputs: { STEPS: blockInput('ps-distance-read') },
    }),
    block('ps-turn', 'motion_turnright', { inputs: { DEGREES: numberInput(8) } }),
    block('ps-grow', 'data_changevariableby', {
      inputs: { VALUE: numberInput(0.035) },
      fields: { VARIABLE: ['distance', variableId] },
    }),
    block('ps-check', 'control_if', {
      inputs: {
        CONDITION: blockInput('ps-too-far'),
        SUBSTACK: substackInput('ps-reset-loop'),
      },
    }),
  )
  const reset = chain(
    block('ps-reset-loop', 'data_setvariableto', {
      inputs: { VALUE: numberInput(0.45) },
      fields: { VARIABLE: ['distance', variableId] },
    }),
  )
  const expressions = [
    variableReporter('ps-distance-read', 'distance', variableId),
    variableReporter('ps-distance-compare', 'distance', variableId),
    block('ps-too-far', 'operator_gt', {
      inputs: {
        OPERAND1: blockInput('ps-distance-compare'),
        OPERAND2: numberInput(7),
      },
    }),
  ]
  return projectWithSprite(assembleBlocks([main, loop, reset], expressions), {
    [variableId]: ['distance', 0.45],
  })
}

function bouncingClonesProject(): Record<string, unknown> {
  const createCloneBlocks = Array.from({ length: 7 }, (_, index) =>
    block(`bc-create-${index}`, 'control_create_clone_of', {
      inputs: { TO: textInput('_myself_') },
    }),
  )
  const main = chain(
    block('bc-flag', 'event_whenflagclicked', { topLevel: true }),
    block('bc-clear', 'pen_clear'),
    block('bc-goto', 'motion_gotoxy', {
      inputs: { X: numberInput(0), Y: numberInput(0) },
    }),
    block('bc-direction', 'motion_pointindirection', {
      inputs: { DIRECTION: blockInput('bc-random-direction-original') },
    }),
    block('bc-pen-down', 'pen_penDown'),
    ...createCloneBlocks,
    block('bc-forever', 'control_forever', {
      inputs: { SUBSTACK: substackInput('bc-move-original') },
    }),
  )
  const originalLoop = chain(
    block('bc-move-original', 'motion_movesteps', { inputs: { STEPS: numberInput(4) } }),
    block('bc-bounce-original', 'motion_ifonedgebounce'),
  )
  const cloneScript = chain(
    block('bc-clone-hat', 'control_start_as_clone', { topLevel: true }),
    block('bc-clone-direction', 'motion_pointindirection', {
      inputs: { DIRECTION: blockInput('bc-random-direction-clone') },
    }),
    block('bc-clone-color', 'pen_setPenColorParamTo', {
      inputs: { VALUE: blockInput('bc-random-hue-clone') },
      fields: { COLOR_PARAM: ['color'] },
    }),
    block('bc-clone-pen-down', 'pen_penDown'),
    block('bc-clone-forever', 'control_forever', {
      inputs: { SUBSTACK: substackInput('bc-move-clone') },
    }),
  )
  const cloneLoop = chain(
    block('bc-move-clone', 'motion_movesteps', { inputs: { STEPS: numberInput(4) } }),
    block('bc-bounce-clone', 'motion_ifonedgebounce'),
  )
  const expressions = [
    block('bc-random-direction-original', 'operator_random', {
      inputs: { FROM: numberInput(0), TO: numberInput(359) },
    }),
    block('bc-random-direction-clone', 'operator_random', {
      inputs: { FROM: numberInput(0), TO: numberInput(359) },
    }),
    block('bc-random-hue-clone', 'operator_random', {
      inputs: { FROM: numberInput(0), TO: numberInput(359) },
    }),
  ]
  return projectWithSprite(
    assembleBlocks([main, originalLoop, cloneScript, cloneLoop], expressions),
    {},
  )
}

function counterBroadcastProject(): Record<string, unknown> {
  const variableId = 'var-count'
  const broadcastId = 'broadcast-tick'
  const main = chain(
    block('cb-flag', 'event_whenflagclicked', { topLevel: true }),
    block('cb-reset', 'data_setvariableto', {
      inputs: { VALUE: numberInput(0) },
      fields: { VARIABLE: ['count', variableId] },
    }),
    block('cb-goto', 'motion_gotoxy', {
      inputs: { X: numberInput(-210), Y: numberInput(0) },
    }),
    block('cb-show', 'looks_show'),
    block('cb-forever', 'control_forever', {
      inputs: { SUBSTACK: substackInput('cb-wait') },
    }),
  )
  const loop = chain(
    block('cb-wait', 'control_wait', { inputs: { DURATION: numberInput(1) } }),
    block('cb-broadcast', 'event_broadcast', {
      inputs: { BROADCAST_INPUT: textInput('tick') },
    }),
  )
  const receiver = chain(
    block('cb-receiver', 'event_whenbroadcastreceived', {
      fields: { BROADCAST_OPTION: ['tick', broadcastId] },
      topLevel: true,
    }),
    block('cb-count-up', 'data_changevariableby', {
      inputs: { VALUE: numberInput(1) },
      fields: { VARIABLE: ['count', variableId] },
    }),
    block('cb-move', 'motion_changexby', { inputs: { DX: numberInput(12) } }),
    block('cb-check-edge', 'control_if', {
      inputs: {
        CONDITION: blockInput('cb-past-edge'),
        SUBSTACK: substackInput('cb-reset-x'),
      },
    }),
  )
  const resetX = chain(block('cb-reset-x', 'motion_setx', { inputs: { X: numberInput(-220) } }))
  const expressions = [
    block('cb-x-position', 'motion_xposition'),
    block('cb-past-edge', 'operator_gt', {
      inputs: {
        OPERAND1: blockInput('cb-x-position'),
        OPERAND2: numberInput(220),
      },
    }),
  ]
  return projectWithSprite(
    assembleBlocks([main, loop, receiver, resetX], expressions),
    { [variableId]: ['count', 0] },
    { [broadcastId]: 'tick' },
  )
}

export const playgroundSamples: PlaygroundSample[] = [
  {
    id: 'pen-spiral',
    name: 'Pen Spiral',
    description: 'A growing pen spiral using variables, motion, and pen blocks.',
    project: penSpiralProject(),
  },
  {
    id: 'bouncing-clones',
    name: 'Bouncing Clones',
    description: 'Seven clones inherit pen state, randomize direction and hue, then bounce.',
    project: bouncingClonesProject(),
  },
  {
    id: 'counter-broadcast',
    name: 'Counter & Broadcast',
    description: 'A once-per-second broadcast increments a stage variable and moves the sprite.',
    project: counterBroadcastProject(),
  },
]
