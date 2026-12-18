#!/usr/bin/env python3
"""Compile an SB3 without executing it, then package an offline Web AOT app."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

from limits import Limits, require_within
from svg_assets import collect_svg_assets

FILES = ('compiler.js', 'compiler.wasm', 'browser.js', 'browser.wasm')
HERE = Path(__file__).resolve().parent


def sha256(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def validate_sb3(path, limits=None):
    limits = limits or Limits.from_env()
    if not path.is_file() or not path.stat().st_size:
        raise ValueError('SB3 is missing or empty')
    require_within(path.stat().st_size, limits.max_input_bytes, 'input SB3 bytes')
    with zipfile.ZipFile(path) as archive:
        entries = archive.infolist()
        names = [entry.filename for entry in entries]
        require_within(len(entries), limits.max_zip_entries, 'ZIP entries')
        if len(names) != len(set(names)):
            raise ValueError('SB3 has duplicate names')
        require_within(sum(entry.file_size for entry in entries), limits.max_expanded_bytes, 'expanded SB3 bytes')
        if 'project.json' not in names:
            raise ValueError('SB3 has no project.json')
        for entry in entries:
            if entry.flag_bits & 1:
                raise ValueError('encrypted SB3 is unsupported')
        info = archive.getinfo('project.json')
        require_within(info.file_size, limits.max_project_json_bytes, 'project.json bytes')
        project = json.loads(archive.read(info))
        if not isinstance(project, dict) or not isinstance(project.get('targets'), list):
            raise ValueError('invalid Scratch 3 project')
        require_within(len(project['targets']), limits.max_targets, 'targets')
    # Never extract ZIP member paths and never invoke uploaded project code.


def validate_runtime(runtime):
    manifest = json.loads((runtime / 'runtime.json').read_text())
    if (not isinstance(manifest, dict) or manifest.get('version') != 1 or
            manifest.get('aotFormat') != 'full-aot-v1' or manifest.get('svgRasterizer') != 'browser-v1' or
            not isinstance(manifest.get('files'), dict) or set(manifest['files']) != set(FILES)):
        raise ValueError('invalid runtime manifest; use prepare.py')
    for name in FILES:
        path = runtime / name
        if path.is_symlink() or not path.is_file() or sha256(path) != manifest['files'][name]:
            raise ValueError('runtime integrity mismatch: ' + name)
    return manifest


def build(input_path, output, runtime, timeout=240):
    input_path, output, runtime = map(lambda p: Path(p).resolve(), (input_path, output, runtime))
    if output.exists():
        raise ValueError('output must be a new directory')
    limits = Limits.from_env()
    validate_sb3(input_path, limits)
    runtime_manifest = validate_runtime(runtime)
    bundled_node = runtime / 'bin' / 'node'
    node = str(bundled_node) if bundled_node.is_file() else shutil.which('node')
    if not node:
        raise ValueError('Node.js is required (runtime/bin/node or PATH)')
    output.parent.mkdir(parents=True, exist_ok=True)
    # Use a fresh working directory; a failed compile never publishes output.
    with tempfile.TemporaryDirectory(prefix='.xyo-web-aot-', dir=output.parent) as work:
        work = Path(work)
        stage = work / 'app'
        sb3 = work / 'project.sb3'
        bundle = work / 'aot.json'
        shutil.copyfile(input_path, sb3)
        env = {k: os.environ[k] for k in ('PATH', 'HOME', 'TMPDIR') if k in os.environ}
        env.update({'XYO_WASM_HOT_EMITTER': 'builtin', 'XYO_PAR': '0', 'XYO_JIT_MEGA': '0'})
        env.update(limits.to_env())
        subprocess.run([node, str(HERE / 'compile.cjs'), str(runtime / 'compiler.js'),
                        str(sb3), str(bundle)], check=True, timeout=timeout, env=env,
                       cwd=work, stdout=subprocess.DEVNULL)
        if not bundle.is_file():
            raise ValueError('compiler produced no bundle')
        require_within(bundle.stat().st_size, limits.max_bundle_bytes, 'AOT bundle bytes')
        data = json.loads(bundle.read_text())
        if not isinstance(data, dict) or data.get('version') != 1 or not isinstance(data.get('scripts'), dict):
            raise ValueError('invalid compiler result')
        compiled, total = data.get('compiledScripts'), data.get('totalScripts')
        if type(compiled) is not int or type(total) is not int or not 0 <= compiled <= total:
            raise ValueError('invalid compiler coverage')
        if compiled != len(data['scripts']):
            raise ValueError('compiler coverage mismatch')
        if data.get('mode') != 'full-aot' or compiled != total:
            raise ValueError('full AOT requires every script to compile; interpreter/partial output is forbidden')
        if any(not isinstance(r, dict) or not isinstance(r.get('code'), dict) or r['code'].get('format') != 'full-aot-v1'
               for r in data['scripts'].values()):
            raise ValueError('compiler returned a non-full-AOT script')
        report = {'version': 1, 'mode': 'full-aot',
                  'compiledScripts': compiled, 'totalScripts': total,
                  'fallbackScripts': 0,
                  'note': 'All project scripts use precompiled resumable Wasm. Interpreter fallback is forbidden.',
                  'runtime': runtime_manifest}
        stage.mkdir()
        for name in ('browser.js', 'browser.wasm'):
            shutil.copyfile(runtime / name, stage / name)
        shutil.copyfile(sb3, stage / 'project.sb3')
        shutil.copyfile(bundle, stage / 'aot.json')
        (stage / 'svg.json').write_text(json.dumps(collect_svg_assets(sb3), ensure_ascii=False), encoding='utf-8')
        shutil.copyfile(HERE / 'index.html', stage / 'index.html')
        # Keep the shipped player self-contained: existing deployments can
        # update just player.js, without changing HTML or adding a dependency.
        (stage / 'player.js').write_bytes((HERE / 'sha256.js').read_bytes() + b'\n' +
                                         (HERE / 'svg.js').read_bytes() + b'\n' +
                                         (HERE / 'player.js').read_bytes())
        report['files'] = {name: sha256(stage / name) for name in
                           ('browser.js', 'browser.wasm', 'project.sb3', 'aot.json', 'svg.json')}
        (stage / 'build.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
        output_files = list(stage.iterdir())
        require_within(len(output_files), limits.max_output_files, 'output files')
        require_within(sum(p.stat().st_size for p in output_files), limits.max_output_bytes, 'output bytes')
        # Both paths are resolved, on the same filesystem, and output was
        # requested as a NEW path. Invocation-owned parents prevent races.
        if output.exists():
            raise ValueError('output appeared during compilation')
        stage.rename(output)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--runtime', required=True, type=Path)
    parser.add_argument('--timeout', type=int, default=240)
    args = parser.parse_args()
    if not 1 <= args.timeout <= 840:
        parser.error('timeout must be 1..840 seconds')
    try:
        report = build(args.input, args.output, args.runtime, args.timeout)
    except (ValueError, OSError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        parser.exit(1, f'web-aot: {error}\n')
    print(json.dumps(report, ensure_ascii=False))


if __name__ == '__main__':
    main()
