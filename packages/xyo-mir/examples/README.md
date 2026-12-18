# xyo-mir samples

This directory contains small TypeScript-subset and C-subset programs, plus generated Scratch
outputs.

## Build the samples

From the repository root:

```bash
cargo run -- compile examples/counter.ts --target scratch --scratch-mode native -o examples/counter.native.sb3
cargo run -- compile examples/counter.ts --target scratch --scratch-mode vm -o examples/counter.vm.sb3
cargo run -- compile examples/counter.ts --target scratch --scratch-mode hybrid -o examples/counter.hybrid.sb3
cargo run -- compile examples/counter.c --target scratch --scratch-mode native -o examples/counter.c.native.sb3
```

For inspectable JSON:

```bash
cargo run -- compile examples/counter.ts --target scratch --scratch-mode native -o examples/counter.native.json
cargo run -- compile examples/counter.ts --target scratch --scratch-mode vm -o examples/counter.vm.json
cargo run -- compile examples/counter.ts --target scratch --scratch-mode hybrid -o examples/counter.hybrid.json
cargo run -- compile examples/counter.c --target json-mir -o examples/counter.c.mir.json
```

## Validate with the local Scratch parser context

```bash
tmpdir=$(mktemp -d)
npm install --prefix "$tmpdir" ajv@6 jszip@3.1.5 pify@4
NODE_PATH="$tmpdir/node_modules" node scripts/validate-with-scratch-parser.js examples/counter.native.sb3
```

Expected output:

```text
parser ok: version=3 targets=2
```
