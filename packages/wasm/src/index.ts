export { compileSb3, compileSb3Async } from './compiler/codegen'
export type { CompiledProject, CompiledScript, HostImportDef } from './compiler/codegen'
export { HOST_IMPORTS } from './compiler/codegen'
export {
  rasterizeProjectCostumes,
  rasterizeProjectCostumesSync,
} from './compiler/costume-rasterizer'
export type { RasterizedCostumeImage } from './compiler/costume-rasterizer'
export { CompileError } from './errors'
export { parseSb3 } from './sb3/parser'
export type { Sb3Block, Sb3Costume, Sb3Project, Sb3Target } from './sb3/types'
export { HostRuntime, MAX_CLONES, WARP_TIMEOUT_MS } from './runtime/host'
export { instantiate, ScratchWasmRuntime } from './runtime/instance'
export type { InstantiateOptions } from './runtime/instance'
export { SoftwareCompositor } from './runtime/compositor'
