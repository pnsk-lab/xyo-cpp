import { expect, test } from 'bun:test';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { zipSync, strToU8 } from 'fflate';
import { UnifiedSB3Executor } from '../src/unified-runtime';
import { LLVMPipeline } from '../src/pipeline';
import type { PipelineToolClient } from '../src/pipeline';

const host = join(import.meta.dir, '../native/build/xyo_browser_unified.mjs');

class UnavailableLLVM implements PipelineToolClient {
  async run(): Promise<never> { throw Error('LLVM pipeline unavailable in hotspot test'); }
  stop() {}
  restart() {}
}

function loopProject() {
  return {
    targets: [{
      isStage: true, name: 'Stage', variables: { score: ['score', 0] },
      lists: {}, broadcasts: {}, blocks: {
        hat: { opcode: 'event_whenflagclicked', next: 'repeat', parent: null, topLevel: true, x: 0, y: 0, inputs: {}, fields: {} },
        repeat: { opcode: 'control_repeat', next: null, parent: 'hat', inputs: { TIMES: [1, [4, '10000']], SUBSTACK: [2, 'change'] }, fields: {} },
        change: { opcode: 'data_changevariableby', next: null, parent: 'repeat', inputs: { VALUE: [1, [4, '1']] }, fields: { VARIABLE: ['score', 'score'] } },
      },
      costumes: [], sounds: [], currentCostume: 0, volume: 100, layerOrder: 0,
    }],
    monitors: [], extensions: [], meta: { semver: '3.0.0' },
  };
}

test('browser runtime enables xyo WASM HotSpot with shared linear memory', async () => {
  const { default: createRuntime } = await import(pathToFileURL(host).href);
  const moduleAny = await createRuntime({
    wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }),
  }) as any;
  let optimized = 0;
  moduleAny.xyoOptimizeWasm = (bytes: Uint8Array) => { optimized++; return bytes; };
  const executor = new UnifiedSB3Executor(moduleAny, new LLVMPipeline(new UnavailableLLVM()));
  try {
    const project = zipSync({ 'project.json': strToU8(JSON.stringify(loopProject())) });
    await executor.load(project);
    expect(executor.mode).toBe('interpreter');
    executor.greenFlag();
    for (let i = 0; i < 1600; i++) executor.step();
    expect(optimized).toBeGreaterThan(0);
    expect((moduleAny.xyoModules?.length ?? 0)).toBeGreaterThan(0);
    const snapshot = executor.snapshot() as any;
    expect(Number(snapshot.targets[0].variables.score)).toBeGreaterThan(0);
  } finally {
    executor.dispose();
  }
});
