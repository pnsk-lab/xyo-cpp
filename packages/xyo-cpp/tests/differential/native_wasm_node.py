#!/usr/bin/env python3
"""Build native-WASM lowering fixtures and execute them in Node."""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("emitter")
    parser.add_argument("node")
    parser.add_argument("check")
    parser.add_argument("out")
    args = parser.parse_args()

    out = Path(args.out)
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True, exist_ok=True)
    emit_env = os.environ.copy()
    # Keep the rollback fixture small; production uses a much larger warp budget.
    emit_env.setdefault("XYO_NATIVE_WASM_FUEL", "4096")
    emitter = subprocess.run([args.emitter, str(out)], env=emit_env)
    if emitter.returncode:
        return emitter.returncode
    return subprocess.call([
        args.node,
        args.check,
        str(out / "add_fn.wasm"),
        str(out / "if_fn.wasm"),
        str(out / "mod_fn.wasm"),
        str(out / "round_fn.wasm"),
        str(out / "mathop_fn.wasm"),
        str(out / "int_fn.wasm"),
        str(out / "string_fn.wasm"),
        str(out / "letter_fn.wasm"),
        str(out / "contains_fn.wasm"),
        str(out / "timer_fn.wasm"),
        str(out / "days_fn.wasm"),
        str(out / "optimized_repeat_fn.wasm"),
        str(out / "repeat_fn.wasm"),
        str(out / "repeat_bail_fn.wasm"),
        str(out / "procedure_fn.wasm"),
        str(out / "procedure_default_fn.wasm"),
        str(out / "divzero_fn.wasm"),
        str(out / "foreach_fn.wasm"),
        str(out / "list_search_fn.wasm"),
        str(out / "list_search_dynamic_fn.wasm"),
        str(out / "list_replace_fn.wasm"),
        str(out / "parfor_fn.wasm"),
    ])


if __name__ == "__main__":
    sys.exit(main())
