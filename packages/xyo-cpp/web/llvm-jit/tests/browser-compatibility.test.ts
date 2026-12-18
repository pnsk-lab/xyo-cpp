import { expect, test } from 'bun:test';
import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { LLVMPipeline, type PipelineToolClient } from '../src/pipeline';
import { BrowserIrCompiler } from '../src/browser-ir-compiler';
import { UnifiedSB3Executor } from '../src/unified-runtime';
import { runTool } from '../src/runtime';
import type { RunRequest, RunResult } from '../src/protocol';

const host = join(import.meta.dir, '../native/build/xyo_browser_unified.mjs');
const cpp = join(import.meta.dir, '../native/build/xyo_browser_ir.mjs');
const hasArtifacts = existsSync(host) && existsSync(join(import.meta.dir, '../native/build/xyo_browser_unified.wasm')) &&
  existsSync(cpp) && existsSync(join(import.meta.dir, '../native/build/xyo_browser_ir.wasm'));

class NativeLLVM implements PipelineToolClient {
  private async factory(name: 'llc' | 'wasm-ld') {
    const file = name === 'llc' ? 'llc-browser.mjs' : 'lld-browser.mjs';
    const imported = await import(pathToFileURL(join(import.meta.dir, '../public/llvm-assets', file)).href);
    return imported.default;
  }
  async run(request: RunRequest): Promise<RunResult> {
    const llcFactory = await this.factory('llc');
    const lldFactory = await this.factory('wasm-ld');
    return runTool({ llc: llcFactory, 'wasm-ld': lldFactory }, request);
  }
  stop() {}
  restart() {}
}

async function runFixture(bytes: Uint8Array, useCpp: boolean, steps = 20) {
  const imports: Promise<unknown>[] = [import(pathToFileURL(host).href)];
  if (useCpp) imports.push(import(pathToFileURL(cpp).href));
  const [runtimeFactory, compilerFactory] = await Promise.all(imports) as any[];
  const runtime = await runtimeFactory.default({ wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }) });
  const compilerModule = useCpp ? await compilerFactory.default() : undefined;
  const pipeline = new LLVMPipeline(new NativeLLVM());
  // The interpreter baseline must not accidentally use the legacy TypeScript
  // emitter. Give it a pipeline that always rejects compilation so
  // UnifiedSB3Executor takes its exact xyo interpreter/WASM HotSpot fallback.
  const interpreterPipeline = {
    compile: async () => { throw Error('compilation disabled for interpreter baseline'); },
    stop() {},
    restart() {},
  } as unknown as LLVMPipeline;
  const executor = new UnifiedSB3Executor(runtime, compilerModule ? pipeline : interpreterPipeline,
    compilerModule ? new BrowserIrCompiler(compilerModule) : undefined);
  try {
    await executor.load(bytes);
    executor.setClock(1000);
    executor.setDeterministicWorkPasses(1);
    executor.seedRandom(12345);
    executor.greenFlag();
    for (let i = 0; i < steps; ++i) {
      executor.setClock(1000 + (i + 1) * 1000 / 30);
      executor.step();
    }
    return {
      snapshot: executor.snapshot(),
      mode: executor.mode,
      compiledCount: executor.compiledCount,
      diagnostic: executor.compileDiagnostic,
    };
  } finally {
    executor.dispose();
    pipeline.stop();
  }
}

const compatibilityFixtures = [
  { path: '../../../tests/fixtures/basic.sb3', llvm: true },
  { path: '../../../tests/fixtures/parfor_fill.sb3', llvm: true },
  { path: '../../../tests/fixtures/par/par_indep.sb3', llvm: false },
  { path: '../../../tests/fixtures/par/par_order.sb3', llvm: false },
  { path: '../../../tests/fixtures/calculator_tests.sb3', llvm: false },
  { path: '../../../tests/fixtures/scratch-parity-test.sb3', llvm: false },
];

const compatibilitySteps = Number(process.env.COMPAT_STEPS || 30);

for (const fixture of compatibilityFixtures) {
  test.skipIf(!hasArtifacts)('browser LLVM output matches the xyo interpreter: ' + fixture.path, async () => {
    const bytes = new Uint8Array(readFileSync(join(import.meta.dir, fixture.path)));
    let interpreted, compiled;
    try {
      interpreted = await runFixture(bytes, false, compatibilitySteps);
      compiled = await runFixture(bytes, true, compatibilitySteps);
    } catch (error) {
      throw Error(fixture.path + ': ' + (error instanceof Error ? error.message : String(error)));
    }
    if (fixture.llvm) {
      expect(compiled.mode, fixture.path + ' diagnostic: ' + compiled.diagnostic).toBe('llvm');
      expect(compiled.compiledCount, fixture.path).toBeGreaterThan(0);
    }
    if (fixture.path.includes('scratch-parity'))
      expect(compiled.compiledCount, fixture.path).toBeGreaterThan(20);
    expect(compiled.snapshot, fixture.path).toEqual(interpreted.snapshot);
  }, 180000);
}
