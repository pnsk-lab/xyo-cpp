# xyo-cpp Browser Web Port

This directory contains the browser port of xyo-cpp. It is built around the real C++ runtime rather than a JavaScript reimplementation:

- `xyo_browser_ir.mjs/.wasm` runs xyo-cpp's actual LLVM IR emitter (`jitEmitScript`) in WebAssembly.
- Browser `llc` and `lld` are also WebAssembly programs and produce wasm32 PIC side modules.
- `xyo_browser_unified.mjs/.wasm` is the real xyo runtime, interpreter, WASM HotSpot JIT, SDL renderer, audio bridge, and dynamic side-module host in one Emscripten `MAIN_MODULE=1` instance.
- GPU-admissible warp `repeat` loops use the xyo GPU loop analyzer and a WGSL/WebGPU compute VM when WebGPU and cross-origin isolation are available. Otherwise they use the exact CPU path.
- The player transfers the visible canvas to the runtime worker as an `OffscreenCanvas`; xyo's SDL renderer draws costumes, pen, text bubbles, monitors and stage UI there instead of approximating them in JavaScript. When WebGPU is available, the captured authoritative SDL frame is uploaded and the visible stage is composed/presented through a WGSL full-stage pipeline.

LLVM compilation is admitted only when xyo-cpp's real compiler can preserve the script's control flow. In addition to straight-line and cooperative warp scripts, the browser compiler uses xyo's stackless LLVM coroutine lowering for scripts with semantic yields (non-warp loop yields, waits, blocking sound/broadcast continuations, procedures and recursive calls). Rejected bodies remain in the same `xyo::Runtime` and use the interpreter/WASM HotSpot path. Compiled entries are inserted behind an internal scheduler block, so mixed compiled/interpreted projects retain Scratch green-flag, event, target ordering, stop and clone-target semantics instead of running all compiled code out of order.

## Current verification

The Node/browser test suite currently covers:

- SB3 → C++ `jitEmitScript` → wasm32 `llc` → wasm32 `lld` → `dlopen` in the live runtime.
- Multiple green-flag scripts with unique side-module symbols.
- Cooperative warp procedure loops (`repeat 2000`) through real LLVM code.
- Browser LLVM coroutine continuations for procedures, recursion, waits, blocking broadcasts, clones, stop, glide, say-for-secs, sound and mixed loop control flow.
- Straight-line pen/motion code through real LLVM helpers.
- Key-event hats compiled through LLVM and dispatched by the normal Scratch input/scheduler path.
- Mixed compiled and yielding scripts with scheduler-order regression coverage.
- Fixture parity: browser LLVM output equals the xyo interpreter on `basic.sb3`, `parfor_fill.sb3`, the parallel scheduler fixtures, `calculator_tests.sb3`, and the large scratch-parity project (all 163 scripts compile with zero diagnostics and the run matches for 100 deterministic steps with `COMPAT_STEPS=100`). The 51 generated coroutine/scheduler fixtures match for 20 deterministic steps (`bun run test:parity`); representative open-ended clone/broadcast/backdrop/loop fixtures match for 100 deterministic steps (`bun run test:parity:open`). The 14 differential probe projects and 19 differential regression projects also match for 20 deterministic steps (`bun run test:parity:probes` and `bun run test:parity:repro`).
- WASM HotSpot execution in the browser runtime.
- Chrome/OffscreenCanvas exact SDL rendering: SVG costumes, draggable sprite mouse input, keyboard input, stop, blue default pen strokes.
- Chrome WebAudio `sound_playuntildone` completion and continuation.
- Chrome ask-and-wait form continuation.
- Chrome WebGPU warp-repeat dispatch, variable writeback, and default blue pen stroke replay.
- Browser MLIR frontend and intra-script Mega procedure fusion metadata/execution through the all-WASM llc/lld pipeline; repeated player loads reuse linked AOT side-module objects.
- WebGPU stage composition validation: the composed WGSL output is read back and every RGB pixel is compared with xyo's authoritative SDL frame, with opaque output alpha.

## Library usage (vp pack)

This project builds with [Vite+](https://viteplus.dev) (`vp`). The player is
packaged as an importable library with `vp pack`:

```bash
cd web/llvm-jit
bun run pack   # vp pack + copies public/llvm-assets into dist-lib/
```

The output in `dist-lib/` is self-contained: `index.js` (typed via
`index.d.ts`), the player/tool workers, and the wasm toolchain/runtime assets.
Consumers import it as a normal module:

```ts
import { createXyoPlayer } from '@xyo-cpp/browser-llvm-jit';

const player = createXyoPlayer({ canvas: document.querySelector('canvas')! });
await player.load(sb3bytes);   // call from a user gesture (audio unlock)
await player.greenFlag();
player.startLoop();            // 30 fps step loop
```

The worker entry points and `llvm-assets/` resolve relative to the packed
module itself, so no manual asset wiring is needed when the whole `dist-lib`
output is served. If the assets are hosted elsewhere (for example the site
already serves them at `/llvm-assets/`), pass `assetBase`; `workerUrl` and
`toolWorkerUrl` can also be overridden. The runtime memory is non-shared,
so cross-origin isolation (COOP/COEP) is NOT required: the player works on a
plain static host such as GitHub Pages (verified by
`tests/browser-astro-playground-e2e.ts`).

## Documentation site integration

The Astro docs site (`site/`, deployed to GitHub Pages) embeds the playground
at `/xyo-cpp/playground/` via `site/src/pages/playground.astro`, which imports
the packed library like any consumer would. The wasm assets are not in git;
the `web-assets` workflow (`.github/workflows/web-assets.yml`) rebuilds them
from main and publishes them as the rolling release `web-assets`
(`llvm-assets.tar.gz`), which the docs workflow downloads before building. Locally:

```bash
# one time: extract llvm-assets.tar.gz into web/llvm-jit/public/
cd web/llvm-jit && bun run pack
cd ../../site && bun install && bun run build   # copies assets into dist/
cd ../web/llvm-jit && bun tests/browser-astro-playground-e2e.ts
```


### CI asset pipeline

`.github/workflows/web-assets.yml` builds `xyo_browser_ir` /
`xyo_browser_unified` on every relevant main push and uploads
`llvm-assets.tar.gz` to the rolling `web-assets` release, then retriggers the
docs deploy. The wasm32 LLVM static libraries and `llc`/`lld` binaries are a
fixed dependency (they do not depend on xyo), so CI does not rebuild them: it
downloads the prebuilt `wasm-llvm-devkit.tar.gz` from the same release. To bump
the LLVM version, run `scripts/build-wasm-llvm.sh` locally once and recreate
the devkit from `native/.llvm-work`:

```
llvm-work/llvm-project-*.src/llvm/{include,cmake}
llvm-work/wasm/{lib,include}
llvm-work/wasm/bin/{llc,lld}.{js,wasm}
```

then upload it as `wasm-llvm-devkit.tar.gz` to the `web-assets` release.

## Playground

`playground.html` is a dogfooding page: it imports the packed library through
the package self-reference (`@xyo-cpp/browser-llvm-jit` → `dist-lib/`), exactly
like an external consumer. Run `bun run pack` first, then `bun run dev` and open
`/playground.html`. The production build (`vp build`) emits it as a second page
next to the index player. `tests/browser-playground-e2e.ts` verifies the whole
packed path (LLVM JIT compile through the library import, MLIR frontend,
WebGPU stage composition) in headless Chrome.

## Build

To regenerate all browser artifacts from a clean tree, with Emscripten SDK, Ninja, CMake, curl and a native C++ compiler:

```bash
source ~/.emsdk/emsdk_env.sh
bash web/llvm-jit/scripts/build-wasm-llvm.sh
```

The helper downloads the pinned LLVM 19.1.7 source release, builds host `llvm-tblgen`, cross-compiles wasm32 LLVM libraries, builds the compiler and browser LLVM tools, and copies artifacts into `web/llvm-jit/public/llvm-assets`.

When the outputs already exist:

```bash
cd web/llvm-jit
bun install
bun run copy:toolchain
bun run dev   # vp dev
```

The CMake browser-runtime targets also copy freshly built `xyo_browser_*` artifacts into `public/llvm-assets`; `copy:host` remains useful when reusing an existing build directory.

The player requires cross-origin isolation for WebGPU (`Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`); the Vite config already sends those headers. Headless Chrome without a GPU can use SwiftShader WebGPU flags such as `--enable-unsafe-webgpu --use-webgpu-adapter=swiftshader`.

## Tests

Use a modern Node first in `PATH` (the emsdk Node works) and LLVM 18 tools for the native linker-side test pipeline:

```bash
cd web/llvm-jit
export PATH=/usr/lib/llvm-18/bin:$HOME/.emsdk/node/24.19.0_64bit/bin:$HOME/.bun/bin:$PATH
bun test tests
bun run check
bun run build
bun run test:browser
bun run test:browser:player
bun run test:browser:pen
bun run test:browser:sound
bun run test:browser:ask
bun run test:browser:webgpu
bun run test:parity
bun run test:parity:open
bun run test:parity:probes
bun run test:parity:repro
```

The browser tests launch Vite plus headless Chrome. They use `/usr/bin/google-chrome-stable` when present and otherwise `/home/ubuntu/.local/bin/google-chrome`.

## Execution model

1. The player loads an SB3 in a dedicated runtime worker and transfers the stage canvas once as an `OffscreenCanvas`.
2. The C++ compiler instance scans every compilable top-level event hat. `jitEmitScript` emits wasm32 LLVM IR and slot metadata for each admitted script; the MLIR-style frontend is used whenever its verifier accepts the script, with native Mega procedure-graph fusion or bounded partial fusion applied before wasm `llc`. Yielding bodies use the switched-resume coroutine shape rather than being flattened into one atomic call.
3. The host verifies pointer size, `JitCtx` layout, NaN tagging, target triple and slot identity metadata.
4. Nested LLVM workers run wasm32 `llc` and `lld`; the resulting PIC side module is validated and dynamically linked into the runtime memory. Linked modules and their ABI metadata are reused through the browser AOT side-module cache, keyed by SB3 bytes, compiler schema, runtime ABI, target and hat.
5. Slots are bound expect-then-seal. Script bodies are replaced only in the loaded project copy by an internal `xyo_compiled_script` block keyed to the sealed entry; original blocks remain unreachable orphans.
6. Scratch starts the real hats normally. When the scheduler reaches the bridge block, the primitive invokes or resumes the side-module coroutine with that real thread/target/runtime context. Suspended generated procedure frames are parked with their owning Scratch thread so the ordinary interpreter does not advance them independently. Rejected scripts are untouched and execute through interpreter/WASM HotSpot in the same runtime.
7. GPU-admissible counted warp loops are deliberately kept on the interpreter path in WebGPU-capable browsers. `control_repeat` compiles the xyo GPU bytecode once per source block and delegates the loop to the WGSL compute VM; lane results and pen records are committed back in Scratch order. Without WebGPU the same loop uses the exact CPU path and may be LLVM-compiled when admissible.

## Current boundaries

- Native ORC fibers cannot execute inside browser wasm: ORC emits host machine code and native fibers switch host stacks, neither of which exists inside a wasm linear-memory sandbox. Their browser equivalents are ahead-of-time wasm32 side modules plus xyo's exported switched-resume LLVM coroutines. Because admissible scripts are compiled before execution rather than tiered from the interpreter, native nested OSR is not needed on this path; scripts rejected by the compiler remain exact interpreter/WASM HotSpot code.
- Native cross-script Mega dispatch is host machine code installed through ORC, so that object cannot execute inside browser wasm. The browser does not need it to cross a host/native boundary: the Scratch scheduler and all compiled script entries already execute inside the same wasm runtime instance. The portable parts of the mechanism are implemented ahead-of-time — the MLIR frontend, intra-script Mega goto/partial procedure fusion, LLVM optimization and AOT side-module reuse — while cross-script ordering stays in the exact xyo scheduler so mixed compiled/interpreted behavior is preserved.
- WebGPU compute is used for GPU-admissible counted warp loops. The final pen records are replayed through xyo's renderer. The visible stage compositor is WebGPU/WGSL, but the authoritative raster pixels are still produced by xyo's SDL renderer; validation mode reads the composed WebGPU output back and compares every RGB pixel with that SDL frame. WebGL is useful to SDL for rendering but has no compute shaders, so non-WebGPU browsers use the exact CPU loop rather than a separate approximate GPU implementation.
- Browser worker timeout recovery is limited after canvas transfer because an `OffscreenCanvas` cannot be transferred twice.
- Side modules share host linear memory and must be treated as trusted code, not as a sandbox for malicious modules. ABI validation prevents accidental incompatibility, not hostile code.
- Cloud variables, video sensing, and extensions outside xyo-cpp's implemented set are outside the scope of the native runtime as well; the browser port does not add separate semantics for them. Real-project performance tuning is separate from the deterministic behavioral parity validated above.
- Binary artifacts and LLVM build products are intentionally Git-ignored.

Components adapted from [pnsk-lab/xyo-editor](https://github.com/pnsk-lab/xyo-editor/tree/main/packages/llvm-wasm) are distributed under its MIT license; see [THIRD_PARTY_LICENSE](THIRD_PARTY_LICENSE). The xyo-cpp source tree remains the one used to build the runtime and compiler.
