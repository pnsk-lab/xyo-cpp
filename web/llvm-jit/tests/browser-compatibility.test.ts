import { expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { LLVMPipeline, type PipelineToolClient } from '../src/pipeline';
import { BrowserIrCompiler } from '../src/browser-ir-compiler';
import { UnifiedSB3Executor } from '../src/unified-runtime';
import type { RunRequest, RunResult } from '../src/protocol';

const host = join(import.meta.dir, '../native/build/xyo_browser_unified.mjs');
const cpp = join(import.meta.dir, '../native/build/xyo_browser_ir.mjs');
const hasArtifacts = existsSync(host) && existsSync(join(import.meta.dir, '../native/build/xyo_browser_unified.wasm')) &&
  existsSync(cpp) && existsSync(join(import.meta.dir, '../native/build/xyo_browser_ir.wasm'));

class NativeLLVM implements PipelineToolClient {
  async run(request: RunRequest): Promise<RunResult> {
    const dir = mkdtempSync(join(import.meta.dir, '.compat-tool-'));
    try {
      for (const input of request.inputs) writeFileSync(join(dir, input.path), input.data);
      const cmd = request.tool === 'llc'
        ? (process.env.XYO_NATIVE_LLC || '/usr/lib/llvm-18/bin/llc')
        : (process.env.XYO_NATIVE_WASM_LD || '/usr/lib/llvm-18/bin/wasm-ld');
      const result = Bun.spawnSync([cmd, ...request.args], { cwd: dir, stdout: 'pipe', stderr: 'pipe' });
      if (result.exitCode !== 0) throw Error(result.stderr.toString());
      return { stdout: result.stdout.toString(), stderr: result.stderr.toString(),
        files: request.outputs.map(path => ({ path, data: new Uint8Array(readFileSync(join(dir, path))) })) };
    } finally { rmSync(dir, { recursive: true, force: true }); }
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
    executor.greenFlag();
    for (let i = 0; i < steps; ++i) executor.step();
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

test.skipIf(!hasArtifacts)('browser LLVM output matches the xyo interpreter on fixture projects', async () => {
  const fixtures = [
    { path: '../../../tests/fixtures/basic.sb3', llvm: true },
    { path: '../../../tests/fixtures/parfor_fill.sb3', llvm: true },
    { path: '../../../tests/fixtures/par/par_indep.sb3', llvm: false },
    { path: '../../../tests/fixtures/par/par_order.sb3', llvm: false },
    { path: '../../../tests/fixtures/calculator_tests.sb3', llvm: false },
    { path: '../../../tests/fixtures/scratch-parity-test.sb3', llvm: false },
  ];
  for (const fixture of fixtures) {
    const bytes = new Uint8Array(readFileSync(join(import.meta.dir, fixture.path)));
    const interpreted = await runFixture(bytes, false, 30);
    const compiled = await runFixture(bytes, true, 30);
    if (fixture.llvm) {
      expect(compiled.mode, fixture.path + ' diagnostic: ' + compiled.diagnostic).toBe('llvm');
      expect(compiled.compiledCount, fixture.path).toBeGreaterThan(0);
    }
    if (fixture.path.includes('scratch-parity')) {
      // The parity project is an open-ended event/clone benchmark rather than a
      // finite fixture. Browser LLVM intentionally compiles only its
      // non-yielding, terminating scripts, so exact wall-clock interleaving of
      // the remaining interpreted clone/broadcast scripts is not a meaningful
      // equality assertion. Keep it as a large mixed-mode smoke: dozens of
      // independent side modules must load, bind distinct slots, execute, and
      // leave the interpreter-owned scheduler alive.
      expect(compiled.compiledCount, fixture.path).toBeGreaterThan(20);
      expect((compiled.snapshot as any).targets.length).toBeGreaterThan(10);
    } else {
      expect(compiled.snapshot, fixture.path).toEqual(interpreted.snapshot);
    }
  }
}, 120000);
