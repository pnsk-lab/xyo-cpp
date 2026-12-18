#!/usr/bin/env python3
"""Build matching compiler/browser runtimes ONCE, outside Lambda invocation.

Enable emsdk first. Output is immutable; select a new directory per revision.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
from build import FILES, sha256

ROOT = Path(__file__).resolve().parents[2]


def prepare(output, build_root, jobs=4):
    output, build_root = Path(output).resolve(), Path(build_root).resolve()
    if output.exists():
        raise ValueError('runtime output must be a new directory')
    if not os.environ.get('EMSDK'):
        raise ValueError('enable emsdk before running prepare.py')
    for kind in ('compiler', 'browser'):
        folder = build_root / kind
        browser = kind == 'browser'
        subprocess.run(['emcmake', 'cmake', '-S', str(ROOT), '-B', str(folder), '-G', 'Ninja',
                        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXE_LINKER_FLAGS=',
                        '-DCMAKE_TOOLCHAIN_FILE=' + str(ROOT / 'cmake/emscripten.cmake'),
                        '-DXYO_JIT_BACKEND=wasm', '-DXYO_BUILD_TESTS=OFF',
                        '-DXYO_SDL2=' + ('ON' if browser else 'OFF'),
                        '-DXYO_REQUIRE_SDL2=' + ('ON' if browser else 'OFF'),
                        '-DXYO_WASM_ASYNCIFY=' + ('ON' if browser else 'OFF'),
                        '-DXYO_WASM_BROWSER=' + ('ON' if browser else 'OFF')], check=True)
        subprocess.run(['cmake', '--build', str(folder), '-j', str(jobs)], check=True)
    output.mkdir(parents=True)
    for kind in ('compiler', 'browser'):
        for suffix in ('js', 'wasm'):
            shutil.copyfile(build_root / kind / ('xyo.' + suffix), output / (kind + '.' + suffix))
    manifest = {'version': 1, 'aotFormat': 'full-aot-v1', 'svgRasterizer': 'browser-v1', 'files': {name: sha256(output / name) for name in FILES}}
    (output / 'runtime.json').write_text(json.dumps(manifest, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--build-root', type=Path, default=ROOT / '.xyo-web-aot')
    parser.add_argument('-j', type=int, choices=range(1, 17), default=4)
    args = parser.parse_args()
    prepare(args.output, args.build_root, args.j)
