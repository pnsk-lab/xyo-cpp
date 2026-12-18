export interface Sb3Block {
  id: string
  opcode: string
  next: string | null
  parent: string | null
  inputs: Record<string, readonly unknown[]>
  fields: Record<string, readonly unknown[]>
  shadow: boolean
  topLevel: boolean
  mutation?: Record<string, unknown>
  x?: number
  y?: number
}

export interface Sb3Costume {
  name: string
  assetId: string
  md5ext: string
  dataFormat: string
  bitmapResolution: number
  rotationCenterX: number
  rotationCenterY: number
  width: number
  height: number
  logicalWidth?: number
  logicalHeight?: number
  pixelWidth?: number
  pixelHeight?: number
  rgba?: Uint8ClampedArray
  data?: Uint8Array
}

export interface Sb3Sound {
  name: string
  assetId: string
  md5ext: string
  dataFormat: string
  rate: number
  sampleCount: number
  data?: Uint8Array
}

export type Sb3Variable = readonly [string, unknown]

export type Sb3List = readonly [string, readonly unknown[]]

export interface Sb3Target {
  name: string
  isStage: boolean
  variables: Record<string, Sb3Variable>
  lists: Record<string, Sb3List>
  broadcasts: Record<string, string>
  blocks: Record<string, Sb3Block>
  currentCostume: number
  costumes: Sb3Costume[]
  sounds: Sb3Sound[]
  volume: number
  layerOrder: number
  visible: boolean
  x: number
  y: number
  size: number
  direction: number
  draggable: boolean
  rotationStyle: string
}

export interface Sb3Monitor {
  id: string
  opcode: string
  params: Record<string, unknown>
  spriteName: string | null
  visible: boolean
}

export interface Sb3Project {
  targets: Sb3Target[]
  monitors: Sb3Monitor[]
  extensions: string[]
  assets: Map<string, Uint8Array>
}
