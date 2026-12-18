#!/usr/bin/env bun
import { readFileSync, readdirSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { LLVMPipeline, type PipelineToolClient } from '../src/pipeline';
import { BrowserIrCompiler } from '../src/browser-ir-compiler';
import { UnifiedSB3Executor } from '../src/unified-runtime';
import { runTool } from '../src/runtime';

const root = join(import.meta.dir, '..');
const fixtureDir = resolve(import.meta.dir,
  process.env.PARITY_FIXTURE_DIR ?? 'fixtures/coroutine');
const steps = Number(process.env.PARITY_STEPS || 20);
const passes = Number(process.env.WORK_PASSES || 1);
const only = process.env.PARITY_ONLY ? new Set(process.env.PARITY_ONLY.split(',')) : null;

class WasmTools implements PipelineToolClient {
  private factories: unknown;
  async load() {
    if (!this.factories) {
      const [{ default: llc }, { default: lld }] = await Promise.all([
        import(pathToFileURL(join(root, 'public/llvm-assets/llc-browser.mjs')).href),
        import(pathToFileURL(join(root, 'public/llvm-assets/lld-browser.mjs')).href),
      ]);
      this.factories = { llc, 'wasm-ld': lld };
    }
    return this.factories as { llc: never; 'wasm-ld': never };
  }
  async run(request: Parameters<typeof runTool>[1]) {
    return runTool(await this.load(), request);
  }
  stop() {}
  restart() {}
}

function diff(a: unknown, b: unknown, path = '$'): string | null {
  if (typeof a !== typeof b) return `${path}: ${String(a)} != ${String(b)}`;
  if (Array.isArray(a) && Array.isArray(b)) {
    if (a.length !== b.length) return `${path}.length: ${a.length} != ${b.length}`;
    for (let i = 0; i < a.length; ++i) {
      const d = diff(a[i], b[i], `${path}[${i}]`);
      if (d) return d;
    }
    return null;
  }
  if (a && b && typeof a === 'object') {
    const ao = a as Record<string, unknown>, bo = b as Record<string, unknown>;
    for (const key of new Set([...Object.keys(ao), ...Object.keys(bo)])) {
      const d = diff(ao[key], bo[key], `${path}.${key}`);
      if (d) return d;
    }
    return null;
  }
  return Object.is(a, b) ? null : `${path}: ${String(a)} != ${String(b)}`;
}

async function snapshotRun(bytes: Uint8Array, mode: 'interpreter' | 'llvm') {
  const [{ default: createRuntime }, { default: createCompiler }] = await Promise.all([
    import(pathToFileURL(join(root, 'native/build/xyo_browser_unified.mjs')).href),
    import(pathToFileURL(join(root, 'native/build/xyo_browser_ir.mjs')).href),
  ]);
  const runtime = await createRuntime({
    wasmMemory: new WebAssembly.Memory({ initial: 2048, maximum: 32768 }),
  });
  const compiler = mode === 'llvm' ? new BrowserIrCompiler(await createCompiler()) : undefined;
  const executor = new UnifiedSB3Executor(runtime, new LLVMPipeline(new WasmTools()), compiler);
  try {
    await executor.load(bytes);
    executor.setClock(1000);
    executor.setDeterministicWorkPasses(passes);
    executor.seedRandom(12345);
    executor.greenFlag();
    const snaps: unknown[] = [];
    for (let i = 0; i < steps; ++i) {
      executor.setClock(1000 + (i + 1) * 1000 / 30);
      executor.step();
      snaps.push(executor.snapshot());
    }
    return {
      count: mode === 'llvm' ? executor.compiledCount : 0,
      diags: mode === 'llvm' ? [...executor.compileDiagnostics] : [],
      snaps,
    };
  } finally {
    executor.dispose();
  }
}

const fixtureNames = readdirSync(fixtureDir);
const fixtures = fixtureNames.filter(name => name.endsWith('.sb3') &&
  (!only || only.has(name) || only.has(name.replace(/\.sb3$/, '')))).sort();
if (!fixtures.length) throw Error('no coroutine parity fixtures selected');
let failures = 0;
for (const name of fixtures) {
  const bytes = new Uint8Array(readFileSync(join(fixtureDir, name)));
  const minCountFile = name.replace(/\.sb3$/, '.mincount');
  const minCount = fixtureNames.includes(minCountFile)
    ? Number(readFileSync(join(fixtureDir, minCountFile), 'utf8'))
    : 0;
  const [interpreted, llvm] = await Promise.all([
    snapshotRun(bytes, 'interpreter'), snapshotRun(bytes, 'llvm')]);
  let first = null as string | null;
  for (let i = 0; i < interpreted.snaps.length && !first; ++i)
    first = diff(interpreted.snaps[i], llvm.snaps[i], `step${i + 1}`);
  if (!first && llvm.count < minCount)
    first = `compiledCount: ${llvm.count} < ${minCount}`;
  if (first) {
    ++failures;
    console.log(`${name} diverge ${first} count ${llvm.count} diags ${llvm.diags.join('; ')}`);
  } else {
    const suffix = llvm.diags.length ? ` diags ${llvm.diags.length}` : '';
    console.log(`${name} ok count ${llvm.count}${suffix}`);
  }
}
if (failures) throw Error(`${failures} coroutine parity fixture(s) diverged`);
console.log(`coroutine parity: ${fixtures.length}/${fixtures.length} fixtures matched for ${steps} steps`);
