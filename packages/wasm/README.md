# scratch2wasm

scratch2wasm compiles Scratch 3.0 projects ahead of time into WebAssembly. It is a 100% pure AOT compiler with no interpreter fallback. If a script uses an unsupported opcode, `compileSb3` fails at compile time and throws `CompileError`.

## Architecture

- The SB3 parser reads a `.sb3` archive or a `project.json` document and normalizes targets, blocks, variables, lists, costumes, and sounds.
- A pure TypeScript WebAssembly binary encoder emits the module bytes. The compiler does not use Binaryen, WABT, or another WebAssembly toolchain.
- The compiler lowers every script to a resumable state-machine coroutine. WebAssembly `br_table` dispatch selects the current program counter. When a block waits or a loop yields, the function stores the program counter in its frame and returns control to the host. The next step resumes the same state.
- Custom blocks that use warp mode run without normal loop yields. A 500 ms watchdog stops runaway warp execution by throwing an error.
- The host runtime implements the exact Scratch 3.0 `Cast` conversion rules, scheduling, clones, variables, lists, input events, pen state, and timing.
- A CPU software compositor renders the stage to a 480 × 360 RGBA frame buffer. It does not require a GPU.

## API example

```ts
import { compileSb3, instantiate } from 'scratch2wasm'

const bytes = await Bun.file('project.sb3').bytes()
const compiled = compileSb3(bytes)
const runtime = instantiate(compiled)

runtime.greenFlag()

runtime.postKey('space', true)
runtime.postKey('space', false)
runtime.postMouse(0, 0, true)

runtime.step(1000 / 30)
runtime.steps(30)

const frame = runtime.compose()
console.log(frame.width, frame.height, frame.rgba.length)

const state = runtime.snapshot()
console.log(state.threadCount)

runtime.dispose()
```

`compileSb3` accepts a `.sb3` archive as `Uint8Array` or `ArrayBuffer`. It also accepts a `project.json` string or object.

`step(dtMs)` advances the virtual clock and runs one scheduler pass. `steps(n, dtMs)` calls `step` `n` times. `compose()` returns `{ width, height, rgba }`. `snapshot()` returns the clock, thread count, targets, variables, lists, and sprite state for inspection and tests.

## Commands

```sh
bun install
bun test
bun run test:sb3
bun run test:minecraft
vp fmt
```

- `bun test` runs the unit and compiler tests.
- `bun run test:sb3` runs the `.sb3` benchmark suite.
- `bun run test:minecraft` runs the Paper Minecraft benchmark.
- `vp fmt` formats the repository.

## License

MIT. See [LICENSE](./LICENSE).
