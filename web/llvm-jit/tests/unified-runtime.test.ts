import { describe, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { zipSync, strToU8 } from 'fflate';
import { LLVMPipeline, type PipelineToolClient } from '../src/pipeline';
import { emitRuntimeIR } from '../src/runtime-ir';
import { verifyBrowserCompilerMetadata } from '../src/compiler-metadata';
import { BrowserIrCompiler, type XyoBrowserIrModule } from '../src/browser-ir-compiler';
import { UnifiedSB3Executor } from '../src/unified-runtime';
import type { RunRequest, RunResult } from '../src/protocol';
import { runTool } from '../src/runtime';

const host = join(import.meta.dir, '../native/build/xyo_browser_unified.mjs');
const cpp = join(import.meta.dir, '../native/build/xyo_browser_ir.mjs');
const hasCpp = existsSync(cpp) && existsSync(join(import.meta.dir, '../native/build/xyo_browser_ir.wasm'));
const hasHost = existsSync(host) && existsSync(join(import.meta.dir, '../native/build/xyo_browser_unified.wasm'));
class NativeLLVM implements PipelineToolClient {
  private async factory(name: 'llc' | 'wasm-ld') {
    const file = name === 'llc' ? 'llc-browser.mjs' : 'lld-browser.mjs';
    const url = pathToFileURL(join(import.meta.dir, '../public/llvm-assets', file)).href;
    const imported = await import(url);
    return imported.default;
  }
  async run(request: RunRequest): Promise<RunResult> {
    // Use the same LLVM 19 wasm tools as the browser. Native system llc is
    // intentionally not a substitute: LLVM IR text is not forward/backward
    // compatible across the coroutine-lowering versions used here.
    const llcFactory = await this.factory('llc');
    const lldFactory = await this.factory('wasm-ld');
    return runTool({ llc: llcFactory, 'wasm-ld': lldFactory }, request);
  }
  stop() {}
  restart() {}
}
function example(next: string | null = 'change') {
  return {
    targets: [{
      isStage: true, name: 'Stage', variables: { score: ['score', 7] },
      lists: {}, broadcasts: {}, blocks: {
        hat: { opcode: 'event_whenflagclicked', next: 'set', parent: null, topLevel: true, x: 0, y: 0, inputs: {}, fields: {} },
        set: { opcode: 'data_setvariableto', next, parent: 'hat', inputs: { VALUE: [1, [4, '40']] }, fields: { VARIABLE: ['score', 'score'] } },
        change: { opcode: 'data_changevariableby', next: null, parent: 'set', inputs: { VALUE: [1, [4, '2']] }, fields: { VARIABLE: ['score', 'score'] } },
      },
      costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
    }],
    monitors: [], extensions: [], meta: { semver: '3.0.0' },
  };
}
const pack = (obj: unknown) => zipSync({ 'project.json': strToU8(JSON.stringify(obj)) });

describe('unified xyo Runtime using real PIC LLVM side module', () => {
  test('rejects native 64-bit compiler metadata against wasm32 runtime', () => {
    const layout = 'e-m:e-p:32:32-i64:64-n32:64-S128';
    const host = 'xyo-browser-ir-abi-v2;ptr_size=4;ctx_size=80;tag_base=7ff8000000000000';
    const valid = {
      version: 1,
      targetIndex: 0,
      targetTriple: 'wasm32-unknown-emscripten',
      dataLayout: layout,
      abiDescriptor: host + ';triple=wasm32-unknown-emscripten;layout=' + layout,
      slots: [{ kind: 0, global: 'xyo_aot_slot_0', keyHex: '73636f7265' }],
    };
    expect(() => verifyBrowserCompilerMetadata(valid, host, 0)).not.toThrow();
    expect(() => verifyBrowserCompilerMetadata({ ...valid, abiDescriptor: valid.abiDescriptor.replace('ptr_size=4', 'ptr_size=8') }, host, 0))
      .toThrow('not wasm32 pointer ABI');
    expect(() => verifyBrowserCompilerMetadata({ ...valid, abiDescriptor: valid.abiDescriptor.replace('ctx_size=80', 'ctx_size=144') }, host, 0))
      .toThrow('LLVM runtime ABI mismatch at ctx_size');
  });
  test('SB3 lowering creates runtime helper calls and real slot metadata', () => {
    const result = emitRuntimeIR(pack(example()));
    expect(result.ir).toContain('call void @xyo_var_change');
    expect(result.ir).toContain('call void @xyo_var_set');
    expect(result.slots).toEqual([{ kind: 0, global: 'xyo_aot_slot_0', keyHex: '73636f7265' }]);
  });
  test.skipIf(!hasHost)('real Emscripten host and side module update one xyo Runtime', async () => {
    const { default: createRuntime } = await import(pathToFileURL(host).href);
    const m = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(m, pipeline);
    try {
      await executor.load(pack(example()));
      expect(executor.mode).toBe('llvm');
      executor.greenFlag();
      executor.step();
      const snapshot = executor.snapshot() as any;
      expect(snapshot.targets[0].variables.score).toBe('42');
    } finally { executor.dispose(); pipeline.stop(); }
  });
  test.skipIf(!hasHost || !hasCpp)('real C++ jitEmitScript compiled as wasm32 executes on the current xyo Runtime', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    try {
      await executor.load(pack(example(null)));
      expect(executor.mode).toBe('llvm');
      expect(executor.compilerBackend).toBe('cpp-jit-emit');
      executor.greenFlag();
      executor.step();
      expect((executor.snapshot() as any).targets[0].variables.score).toBe('40');
    } finally { executor.dispose(); pipeline.stop(); }
  });
  test.skipIf(!hasHost || !hasCpp)('real C++ jitEmitScript compiles and invokes multiple green-flag scripts', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const target = (name: string, varName: string, value: string, hat: string) => {
      const variables: Record<string, [string, number]> = { [varName]: [varName, 0] };
      const blocks: Record<string, unknown> = {
        [hat]: { opcode: 'event_whenflagclicked', next: 'set0', parent: null, topLevel: true, x: 0, y: 0, inputs: {}, fields: {} },
      };
      // More than ten AOT slots used to expose fragile textual symbol
      // rewriting (xyo_aot_slot_1 is a prefix of xyo_aot_slot_10). Keeping
      // this shape in the multiple-module test guards native symbol suffixes.
      for (let i = 0; i < 12; ++i) {
        const id = i ? varName + i : varName;
        variables[id] = [id, 0];
        blocks['set' + i] = {
          opcode: 'data_setvariableto', next: i === 11 ? null : 'set' + (i + 1), parent: i ? 'set' + (i - 1) : hat,
          inputs: { VALUE: [1, [4, i ? String(i) : value]] }, fields: { VARIABLE: [id, id] },
        };
      }
      return {
        isStage: false, name, variables, lists: {}, broadcasts: {}, blocks,
        costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
      };
    };
    const project = { targets: [target('A', 'a', '11', 'hatA'), target('B', 'b', '22', 'hatB')], monitors: [], extensions: [], meta: { semver: '3.0.0' } };
    try {
      await executor.load(pack(project));
      expect(executor.mode).toBe('llvm');
      expect(executor.compilerBackend).toBe('cpp-jit-emit');
      expect(executor.compiledCount).toBe(2);
      executor.greenFlag();
      executor.step();
      const snapshot = executor.snapshot() as any;
      expect(snapshot.targets[0].variables.a).toBe('11');
      expect(snapshot.targets[1].variables.b).toBe('22');
    } finally { executor.dispose(); pipeline.stop(); }
  });

  test.skipIf(!hasHost || !hasCpp)('real C++ jitEmitScript compiles a key event behind the Scratch scheduler', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const project = { targets: [{
      isStage: true, name: 'Stage', variables: { score: ['score', 7] }, lists: {}, broadcasts: {}, blocks: {
        keyhat: { opcode: 'event_whenkeypressed', next: 'change', parent: null, topLevel: true, inputs: {}, fields: { KEY_OPTION: ['space', null] } },
        change: { opcode: 'data_changevariableby', next: null, parent: 'keyhat', inputs: { VALUE: [1, [4, '3']] }, fields: { VARIABLE: ['score', 'score'] } },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
    }], monitors: [], extensions: [], meta: { semver: '3.0.0' } };
    try {
      await executor.load(pack(project));
      expect(executor.mode).toBe('llvm');
      expect(executor.compiledCount).toBe(1);
      executor.key(' ', true);
      for (let i = 0; i < 5; ++i) executor.step();
      executor.key(' ', false);
      expect((executor.snapshot() as any).targets[0].variables.score).toBe('10');
    } finally { executor.dispose(); pipeline.stop(); }
  });

  test.skipIf(!hasHost || !hasCpp)('mixed compilable and yielding green-flag scripts share exact scheduler ordering', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const compiledTarget = {
      isStage: false, name: 'Compiled', variables: { a: ['a', 0] }, lists: {}, broadcasts: {}, blocks: {
        hatA: { opcode: 'event_whenflagclicked', next: 'setA', parent: null, topLevel: true, inputs: {}, fields: {} },
        setA: { opcode: 'data_setvariableto', next: null, parent: 'hatA', inputs: { VALUE: [1, [4, '11']] }, fields: { VARIABLE: ['a', 'a'] } },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
    };
    const yieldingTarget = {
      isStage: false, name: 'Yielding', variables: { b: ['b', 0] }, lists: {}, broadcasts: {}, blocks: {
        hatB: { opcode: 'event_whenflagclicked', next: 'wait', parent: null, topLevel: true, inputs: {}, fields: {} },
        wait: { opcode: 'control_wait', next: 'setB', parent: 'hatB', inputs: { DURATION: [1, [4, '0.01']] }, fields: {} },
        setB: { opcode: 'data_setvariableto', next: null, parent: 'wait', inputs: { VALUE: [1, [4, '22']] }, fields: { VARIABLE: ['b', 'b'] } },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 1,
    };
    try {
      await executor.load(pack({ targets: [compiledTarget, yieldingTarget], monitors: [], extensions: [], meta: { semver: '3.0.0' } }));
      expect(executor.mode).toBe('llvm');
      expect(executor.compiledCount).toBe(2);
      executor.greenFlag();
      for (let i = 0; i < 8; ++i) executor.step();
      const snapshot = executor.snapshot() as any;
      expect(snapshot.targets[0].variables.a).toBe('11');
      expect(snapshot.targets[1].variables.b).toBe('22');
    } finally { executor.dispose(); pipeline.stop(); }
  });

  test.skipIf(!hasHost || !hasCpp)('compiled bridge preserves script ordering against an interpreted script', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const target = {
      isStage: true, name: 'Stage', variables: { x: ['x', 0], z: ['z', 0] }, lists: {}, broadcasts: {}, blocks: {
        hatA: { opcode: 'event_whenflagclicked', next: 'setX', parent: null, topLevel: true, inputs: {}, fields: {}, x: 0, y: 0 },
        setX: { opcode: 'data_setvariableto', next: 'wait', parent: 'hatA', inputs: { VALUE: [1, [4, '1']] }, fields: { VARIABLE: ['x', 'x'] } },
        wait: { opcode: 'control_wait', next: null, parent: 'setX', inputs: { DURATION: [1, [4, '0.01']] }, fields: {} },
        hatB: { opcode: 'event_whenflagclicked', next: 'setZ', parent: null, topLevel: true, inputs: {}, fields: {}, x: 0, y: 200 },
        setZ: { opcode: 'data_setvariableto', next: null, parent: 'hatB', inputs: { VALUE: [3, 'readX', [4, '0']] }, fields: { VARIABLE: ['z', 'z'] } },
        readX: { opcode: 'data_variable', next: null, parent: 'setZ', inputs: {}, fields: { VARIABLE: ['x', 'x'] } },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
    };
    try {
      await executor.load(pack({ targets: [target], monitors: [], extensions: [], meta: { semver: '3.0.0' } }));
      expect(executor.mode).toBe('llvm');
      expect(executor.compiledCount).toBe(2);
      executor.greenFlag();
      executor.step();
      const snapshot = executor.snapshot() as any;
      expect(snapshot.targets[0].variables.x).toBe('1');
      expect(snapshot.targets[0].variables.z).toBe('1');
    } finally { executor.dispose(); pipeline.stop(); }
  });

  test.skipIf(!hasHost || !hasCpp)('real C++ jitEmitScript compiles a warp repeat/procedure loop', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const mutation = {
      tagName: 'mutation', children: [], proccode: 'fill %s', argumentids: '["argN"]',
      argumentnames: '["n"]', argumentdefaults: '["0"]', warp: 'true',
    };
    const project = { targets: [
      { isStage: true, name: 'Stage', variables: {}, lists: {}, broadcasts: {}, blocks: {}, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0 },
      { isStage: false, name: 'S', variables: { vi: ['i', 0] }, lists: {}, broadcasts: {}, blocks: {
        hat: { opcode: 'event_whenflagclicked', next: 'call', parent: null, inputs: {}, fields: {}, topLevel: true, shadow: false },
        call: { opcode: 'procedures_call', next: null, parent: 'hat', inputs: { argN: [1, 'argn'] }, fields: {}, topLevel: false, shadow: false, mutation },
        argn: { opcode: 'math_number', next: null, parent: 'call', inputs: {}, fields: { NUM: [2000, null] }, topLevel: false, shadow: true },
        def: { opcode: 'procedures_definition', next: 'loop', parent: null, inputs: { custom_block: [1, 'proto'] }, fields: {}, topLevel: true, shadow: false },
        proto: { opcode: 'procedures_prototype', next: null, parent: 'def', inputs: { argN: [1, 'argn2'] }, fields: {}, topLevel: false, shadow: true, mutation },
        argn2: { opcode: 'argument_reporter_string_number', next: null, parent: 'proto', inputs: {}, fields: { VALUE: ['n', null] }, topLevel: false, shadow: true },
        loop: { opcode: 'control_repeat', next: null, parent: 'def', inputs: { TIMES: [1, [4, '2000']], SUBSTACK: [2, 'chg'] }, fields: {}, topLevel: false, shadow: false },
        chg: { opcode: 'data_changevariableby', next: null, parent: 'loop', inputs: { VALUE: [1, [4, '1']] }, fields: { VARIABLE: ['i', 'vi'] }, topLevel: false, shadow: false },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 1 },
    ], monitors: [], extensions: [], meta: { semver: '3.0.0' } };
    try {
      await executor.load(pack(project));
      expect(executor.mode).toBe('llvm');
      expect(executor.compilerBackend).toBe('cpp-jit-emit');
      expect(executor.compiledCount).toBe(1);
      executor.greenFlag();
      executor.step();
      expect((executor.snapshot() as any).targets[1].variables.vi).toBe('2000');
    } finally { executor.dispose(); pipeline.stop(); }
  });

  test.skipIf(!hasHost || !hasCpp)('warp forever loops use resumable LLVM coroutine admission', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const mutation = {
      tagName: 'mutation', children: [], proccode: 'spin', argumentids: '[]',
      argumentnames: '[]', argumentdefaults: '[]', warp: 'true',
    };
    const project = { targets: [{
      isStage: true, name: 'Stage', variables: { vi: ['i', 0] }, lists: {}, broadcasts: {}, blocks: {
        hat: { opcode: 'event_whenflagclicked', next: 'call', parent: null, inputs: {}, fields: {}, topLevel: true },
        call: { opcode: 'procedures_call', next: null, parent: 'hat', inputs: {}, fields: {}, mutation },
        def: { opcode: 'procedures_definition', next: 'loop', parent: null, inputs: { custom_block: [1, 'proto'] }, fields: {}, topLevel: true },
        proto: { opcode: 'procedures_prototype', next: null, parent: 'def', inputs: {}, fields: {}, shadow: true, mutation },
        loop: { opcode: 'control_forever', next: null, parent: 'def', inputs: { SUBSTACK: [2, 'chg'] }, fields: {} },
        chg: { opcode: 'data_changevariableby', next: null, parent: 'loop', inputs: { VALUE: [1, [4, '1']] }, fields: { VARIABLE: ['i', 'vi'] } },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
    }], monitors: [], extensions: [], meta: { semver: '3.0.0' } };
    try {
      await executor.load(pack(project));
      // Do not green-flag this unbounded project. Admission is the point:
      // the browser side module now owns a switched-resume coroutine, so a
      // warp watchdog suspension no longer requires a native Fiber.
      expect(executor.mode).toBe('llvm');
      expect(executor.compilerBackend).toBe('cpp-jit-emit');
      expect(executor.compiledCount).toBe(1);
    } finally { executor.dispose(); pipeline.stop(); }
  });

  test.skipIf(!hasHost || !hasCpp)('recursive non-warp procedures use resumable LLVM coroutine admission', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const mutation = {
      tagName: 'mutation', children: [], proccode: 'recurse', argumentids: '[]',
      argumentnames: '[]', argumentdefaults: '[]', warp: 'false',
    };
    const project = { targets: [{
      isStage: true, name: 'Stage', variables: {}, lists: {}, broadcasts: {}, blocks: {
        hat: { opcode: 'event_whenflagclicked', next: 'call', parent: null, inputs: {}, fields: {}, topLevel: true },
        call: { opcode: 'procedures_call', next: null, parent: 'hat', inputs: {}, fields: {}, mutation },
        def: { opcode: 'procedures_definition', next: 'recall', parent: null, inputs: { custom_block: [1, 'proto'] }, fields: {}, topLevel: true },
        proto: { opcode: 'procedures_prototype', next: null, parent: 'def', inputs: {}, fields: {}, shadow: true, mutation },
        recall: { opcode: 'procedures_call', next: null, parent: 'def', inputs: {}, fields: {}, mutation },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
    }], monitors: [], extensions: [], meta: { semver: '3.0.0' } };
    try {
      await executor.load(pack(project));
      // Do not green-flag this infinite recursion. Recursive procedure
      // coroutines propagate suspension through the call graph instead of
      // requiring a native Fiber stack.
      expect(executor.mode).toBe('llvm');
      expect(executor.compilerBackend).toBe('cpp-jit-emit');
      expect(executor.compiledCount).toBe(1);
    } finally { executor.dispose(); pipeline.stop(); }
  });

  test.skipIf(!hasHost || !hasCpp)('real C++ jitEmitScript executes pen and motion helpers exactly', async () => {
    const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
      import(pathToFileURL(host).href),
      import(pathToFileURL(cpp).href),
    ]);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const compiler = await createCompiler();
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(compiler));
    const project = { targets: [
      { isStage: true, name: 'Stage', variables: {}, lists: {}, broadcasts: {}, blocks: {}, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0 },
      { isStage: false, name: 'Painter', variables: {}, lists: {}, broadcasts: {}, blocks: {
        hat: { opcode: 'event_whenflagclicked', next: 'down', parent: null, inputs: {}, fields: {}, topLevel: true },
        down: { opcode: 'pen_penDown', next: 'move', parent: 'hat', inputs: {}, fields: {} },
        move: { opcode: 'motion_movesteps', next: 'up', parent: 'down', inputs: { STEPS: [1, [4, '60']] }, fields: {} },
        up: { opcode: 'pen_penUp', next: null, parent: 'move', inputs: {}, fields: {} },
      }, costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 1, visible: false, x: -30, y: 0, size: 100, direction: 90, draggable: false, rotationStyle: 'all around' },
    ], monitors: [], extensions: [], meta: { semver: '3.0.0' } };
    try {
      await executor.load(pack(project));
      expect(executor.mode).toBe('llvm');
      expect(executor.compilerBackend).toBe('cpp-jit-emit');
      executor.greenFlag();
      executor.step();
      const snapshot = executor.snapshot() as any;
      expect(snapshot.targets[1].x).toBe(30);
      expect(snapshot.pen.at(-1)).toMatchObject({ type: 'line', x0: -30, y0: 0, x1: 30, y1: 0 });
    } finally { executor.dispose(); pipeline.stop(); }
  });
  test.skipIf(!hasHost)('optional C++ compiler ABI is checked and its IR executes on the real host', async () => {
    const { default: createRuntime } = await import(pathToFileURL(host).href);
    const runtime = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const hostBytes = runtime.HEAPU8 as Uint8Array;
    const hostPtr = runtime._xyo_browser_abi_descriptor();
    let end = hostPtr;
    while (hostBytes[end]) end++;
    const abi = new TextDecoder().decode(hostBytes.subarray(hostPtr, end));
    const input = pack(example());
    const lowered = emitRuntimeIR(input);
    const layout = 'e-m:e-p:32:32-i64:64-n32:64-S128';
    const writer = new TextEncoder();
    const memory = new Uint8Array(new ArrayBuffer(20000));
    let cursor = 1024;
    const put = (value: string) => {
      const pos = cursor, bytes = writer.encode(value + '\0');
      memory.set(bytes, pos);
      cursor += bytes.length;
      return pos;
    };
    const irPtr = put(lowered.ir);
    const metaPtr = put(JSON.stringify({
      version: 1, targetIndex: 0, hat: 'hat', targetTriple: 'wasm32-unknown-emscripten',
      dataLayout: layout,
      abiDescriptor: abi + ';triple=wasm32-unknown-emscripten;layout=' + layout,
      slots: lowered.slots,
    }));
    const api: XyoBrowserIrModule = {
      HEAPU8: memory,
      _malloc: () => 16,
      _free: () => {},
      _xyo_browser_ir_compile: () => 64,
      _xyo_browser_ir_ok: () => 1,
      _xyo_browser_ir_text: () => irPtr,
      _xyo_browser_ir_metadata: () => metaPtr,
      _xyo_browser_ir_error: () => 0,
      _xyo_browser_ir_destroy: () => {},
    };
    const pipeline = new LLVMPipeline(new NativeLLVM());
    const executor = new UnifiedSB3Executor(runtime, pipeline, new BrowserIrCompiler(api));
    try {
      await executor.load(input);
      expect(executor.mode).toBe('llvm');
      expect(executor.compilerBackend).toBe('cpp-jit-emit');
      executor.greenFlag();
      executor.step();
      expect((executor.snapshot() as any).targets[0].variables.score).toBe('42');
    } finally { executor.dispose(); pipeline.stop(); }
  });
  test.skipIf(!hasHost)('unsupported scripts fall back to xyo interpreter', async () => {
    const { default: createRuntime } = await import(pathToFileURL(host).href);
    const m = await createRuntime({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
    const executor = new UnifiedSB3Executor(m, new LLVMPipeline(new NativeLLVM()));
    try {
      const project = example();
      project.targets[0].blocks.set.opcode = 'data_setvariableto';
      project.targets[0].blocks.hat.next = 'set';
      // A second top-level hat makes the LLVM gate refuse the project.
      const blocks = project.targets[0].blocks as Record<string, any>;
      blocks.extra = { opcode: 'event_whenflagclicked', next: null, topLevel: true, parent: null, inputs: {}, fields: {} };
      await executor.load(pack(project));
      expect(executor.mode).toBe('interpreter');
      executor.greenFlag();
      executor.step();
      expect((executor.snapshot() as any).targets[0].variables.score).toBe('42');
    } finally { executor.dispose(); }
  });
});
