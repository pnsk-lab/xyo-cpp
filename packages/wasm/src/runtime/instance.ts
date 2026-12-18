import type { CompiledProject } from '../compiler/codegen'
import { HostRuntime } from './host'

export interface InstantiateOptions {
  turboMode?: boolean
}

export class ScratchWasmRuntime {
  readonly host: HostRuntime
  readonly compiled: CompiledProject
  private readonly instance: WebAssembly.Instance

  constructor(compiled: CompiledProject, options?: InstantiateOptions) {
    this.compiled = compiled
    this.host = new HostRuntime(compiled.project, compiled.scripts, compiled.constants, {
      turbo: options?.turboMode ?? false,
      memoryLayout: compiled.memoryLayout,
    })
    const mod = new WebAssembly.Module(Uint8Array.from(compiled.wasmBytes))
    this.instance = new WebAssembly.Instance(mod, { env: this.host.imports })
    this.host.bindExports(this.instance.exports as Record<string, unknown>)
  }

  greenFlag(): void {
    this.host.greenFlag()
  }

  step(dtMs?: number): void {
    this.host.step(dtMs ?? 1000 / 30)
  }

  steps(n: number, dtMs?: number): void {
    for (let i = 0; i < n; i++) this.step(dtMs)
  }

  compose(): { width: number; height: number; rgba: Uint8ClampedArray } {
    return this.host.compose()
  }

  postKey(key: string, isDown: boolean): void
  postKey(key: number, isDown: boolean): void
  postKey(key: string | number, isDown: boolean): void {
    this.host.postKey(key, isDown)
  }

  postMouse(x: number, y: number, isDown: boolean): void {
    this.host.postMouse(x, y, isDown)
  }

  postAnswer(text: string): void {
    this.host.postAnswer(text)
  }

  setClock(ms: number): void {
    this.host.setClock(ms)
  }

  setTurboMode(enabled: boolean): void {
    this.host.setTurboMode(enabled)
  }

  stopAll(): void {
    this.host.stopAll()
  }

  getVar(name: string, sprite?: string): unknown {
    return this.host.getVarByName(name, sprite)
  }

  getList(name: string, sprite?: string): unknown[] | undefined {
    return this.host.getListByName(name, sprite)
  }

  getTarget(name: string): Record<string, unknown> | undefined {
    return this.host.getTargetSnapshot(name)
  }

  snapshot(): Record<string, unknown> {
    return this.host.snapshot()
  }

  dispose(): void {
    this.host.dispose()
  }
}

export function instantiate(
  compiled: CompiledProject,
  options?: InstantiateOptions,
): ScratchWasmRuntime {
  return new ScratchWasmRuntime(compiled, options)
}
