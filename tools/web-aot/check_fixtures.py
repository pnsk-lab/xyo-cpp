#!/usr/bin/env python3
"""Acceptance tests against real Scratch VM execute/*.sb3 fixtures.

Each fixture must BUILD AS FULL AOT before its precompiled Wasm is run by
xyo's existing `test` command. Unsupported projects are recorded as compile
rejections, never as passing tests. No SB2 conversion or interpreter oracle is
used. The supplied runtime must include the full-AOT Execute trap.

Example:
  python3 tools/web-aot/check_fixtures.py --runtime .xyo-web-aot/runtime-full2 \
    --jobs 2 --timeout 8 --report .xyo-web-aot/execute-full-aot.json
"""
import argparse
from collections import Counter
from concurrent.futures import ProcessPoolExecutor, as_completed
from datetime import datetime, timezone
import fnmatch
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import traceback

import build as exporter

ROOT = Path(__file__).resolve().parents[2]
RUNNER = r"""'use strict';
const path = require('node:path');
const [runtime, input] = process.argv.slice(2);
if (!runtime || !input) throw new Error('runtime folder and input SB3 required');
const createXyo = require(path.join(runtime, 'compiler.js'));
createXyo({
  wasmMemory: new WebAssembly.Memory({initial:256, maximum:32768}),
  locateFile: name => name.endsWith('.wasm') ? path.join(runtime, 'compiler.wasm') : name,
  arguments: ['test', input, '--jit=eager', '--no-mega'],
}).catch(error => {
  if (error && error.name === 'ExitStatus') process.exitCode = error.status | 0;
  else { console.error(error); process.exitCode = 1; }
});
"""


def tail(path, limit):
    """Read only the bounded end of a subprocess's disk log."""
    if not path.is_file():
        return ''
    with path.open('rb') as stream:
        stream.seek(0, 2)
        size = stream.tell()
        stream.seek(max(0, size - limit))
        data = stream.read(limit)
    return data.decode('utf-8', errors='replace')


def node_for(runtime):
    bundled = runtime / 'bin' / 'node'
    return str(bundled) if bundled.is_file() else shutil.which('node')


def clean_environment(work, bundle):
    env = {name: os.environ[name] for name in ('PATH', 'LD_LIBRARY_PATH', 'LANG', 'LC_ALL')
           if name in os.environ}
    env.update(HOME=str(work), TMPDIR=str(work), XYO_WEB_AOT=str(bundle),
               XYO_JIT_MODE='eager', XYO_JIT_MEGA='0', XYO_NESTED_WASM='0',
               XYO_PAR='0', XYO_AUDIO_SYNC='1', XYO_SEED='123')
    return env


def check_one(job):
    """ProcessPool isolates compiler stderr and mutable environment per job."""
    fixture = Path(job['fixture'])
    runtime = Path(job['runtime'])
    started = time.monotonic()
    result = {'fixture': str(fixture), 'name': fixture.name, 'status': 'HARNESS_ERROR'}
    retained = None
    if job['keep_outputs']:
        # A unique, invocation-owned directory: never overwrite old failures.
        parent = Path(job['keep_outputs'])
        retained = Path(tempfile.mkdtemp(prefix=fixture.stem + '-', dir=parent))
        workspace = retained
        temporary = None
    else:
        temporary = tempfile.TemporaryDirectory(prefix='xyo-full-aot-fixture-')
        workspace = Path(temporary.name)
    try:
        output = workspace / 'app'
        compile_log = workspace / 'compile.stderr.log'
        # build.build intentionally inherits compiler stderr. Redirect OS fd2
        # inside this dedicated worker process, not process-global Python
        # redirect_stderr in a parallel thread (which would mix fixture logs).
        sys.stderr.flush()
        saved_stderr = os.dup(2)
        try:
            with compile_log.open('wb') as log:
                os.dup2(log.fileno(), 2)
                try:
                    report = exporter.build(fixture, output, runtime,
                                            timeout=job['compile_timeout'])
                except subprocess.TimeoutExpired as error:
                    result.update(status='COMPILE_TIMEOUT', error=str(error))
                    return result
                except (ValueError, subprocess.CalledProcessError, OSError, exporter.zipfile.BadZipFile) as error:
                    result.update(status='COMPILE_REJECTED', error=str(error))
                    return result
        finally:
            sys.stderr.flush()
            os.dup2(saved_stderr, 2)
            os.close(saved_stderr)
            result['compileStderrTail'] = tail(compile_log, job['tail_bytes'])
            result['compileSeconds'] = round(time.monotonic() - started, 4)
        # Independently check the key contract instead of accepting any
        # exporter version that happens to return success.
        if (report.get('mode') != 'full-aot' or report.get('fallbackScripts') != 0 or
                report.get('compiledScripts') != report.get('totalScripts')):
            result.update(status='COMPILE_REJECTED', error='exporter did not produce complete full-AOT coverage')
            return result
        result['compiledScripts'] = report['compiledScripts']
        result['totalScripts'] = report['totalScripts']
        if job['compile_only']:
            result['status'] = 'COMPILED'
            return result
        runner = workspace / 'runner.cjs'
        runner.write_text(RUNNER, encoding='utf-8')
        stdout, stderr = workspace / 'runtime.stdout.log', workspace / 'runtime.stderr.log'
        command = [node_for(runtime), str(runner), str(runtime), str(output / 'project.sb3')]
        execution_started = time.monotonic()
        try:
            with stdout.open('wb') as out, stderr.open('wb') as err:
                execution = subprocess.run(command, cwd=workspace,
                    env=clean_environment(workspace, output / 'aot.json'),
                    stdin=subprocess.DEVNULL, stdout=out, stderr=err,
                    timeout=job['timeout'], check=False, shell=False)
            result['returnCode'] = execution.returncode
            result['status'] = 'PASS' if execution.returncode == 0 else 'RUNTIME_FAILED'
        except subprocess.TimeoutExpired as error:
            result.update(status='RUNTIME_TIMEOUT', error=str(error))
        finally:
            result['runtimeSeconds'] = round(time.monotonic() - execution_started, 4)
            result['stdoutTail'] = tail(stdout, job['tail_bytes'])
            result['stderrTail'] = tail(stderr, job['tail_bytes'])
        return result
    except Exception as error:
        result.update(status='HARNESS_ERROR', error=str(error), traceback=traceback.format_exc()[-job['tail_bytes']:])
        return result
    finally:
        result['seconds'] = round(time.monotonic() - started, 4)
        if retained:
            result['outputDirectory'] = str(retained)
        if temporary:
            temporary.cleanup()


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--runtime', required=True, type=Path)
    parser.add_argument('--fixtures', type=Path, default=ROOT / 'refs/scratch-vm/test/fixtures/execute')
    parser.add_argument('--jobs', type=int, choices=range(1, 5), default=2)
    parser.add_argument('--timeout', type=float, default=8,
                        help='per-fixture runtime timeout in seconds (default: 8)')
    parser.add_argument('--compile-timeout', type=float, default=30,
                        help='per-fixture compiler timeout in seconds (default: 30)')
    parser.add_argument('--compile-only', action='store_true',
                        help='report COMPILED, not PASS; do not execute fixtures')
    parser.add_argument('--match', default='*.sb3', help='basename glob filter within *.sb3 fixtures')
    parser.add_argument('--limit', type=int, help='run first N matching SB3 fixtures, sorted by name')
    parser.add_argument('--tail-bytes', type=int, default=16384)
    parser.add_argument('--keep-outputs', type=Path, help='keep per-fixture apps/logs in unique debug directories')
    parser.add_argument('--report', type=Path, help='also write full JSON report here; default is stdout only')
    args = parser.parse_args(argv)
    if not 0 < args.timeout <= 3600 or not 0 < args.compile_timeout <= 3600:
        parser.error('timeouts must be positive and at most 3600 seconds')
    if args.limit is not None and args.limit <= 0:
        parser.error('--limit must be positive')
    if not 1024 <= args.tail_bytes <= 1024 * 1024:
        parser.error('--tail-bytes must be between 1024 and 1048576')
    return args


def main(argv=None):
    args = parse_args(argv)
    runtime, fixtures = args.runtime.resolve(), args.fixtures.resolve()
    try:
        exporter.validate_runtime(runtime)
        if not node_for(runtime):
            raise ValueError('Node.js not available in runtime/bin/node or PATH')
        if not fixtures.is_dir():
            raise ValueError('execute fixture directory is missing: ' + str(fixtures))
        selected = sorted((p.resolve() for p in fixtures.glob('*.sb3')
                           if p.is_file() and fnmatch.fnmatchcase(p.name, args.match)), key=lambda p: p.name)
        if args.limit:
            selected = selected[:args.limit]
        if not selected:
            raise ValueError('no matching .sb3 fixtures; SB2 files are intentionally excluded')
        keep = args.keep_outputs.resolve() if args.keep_outputs else None
        if keep:
            keep.mkdir(parents=True, exist_ok=True)
    except (ValueError, OSError) as error:
        print('fixture harness: ' + str(error), file=sys.stderr)
        return 2
    started_at = datetime.now(timezone.utc).isoformat()
    started = time.monotonic()
    jobs = [{'fixture': str(p), 'runtime': str(runtime), 'timeout': args.timeout,
             'compile_timeout': args.compile_timeout, 'compile_only': args.compile_only,
             'tail_bytes': args.tail_bytes, 'keep_outputs': str(keep) if keep else None}
            for p in selected]
    results = []
    with ProcessPoolExecutor(max_workers=args.jobs) as executor:
        pending = {executor.submit(check_one, job): job for job in jobs}
        for future in as_completed(pending):
            job = pending[future]
            try:
                result = future.result()
            except Exception as error:
                result = {'fixture': job['fixture'], 'name': Path(job['fixture']).name,
                          'status': 'HARNESS_ERROR', 'error': str(error)}
            results.append(result)
            print(f"[{len(results)}/{len(jobs)}] {result['status']}: {result['name']}", file=sys.stderr, flush=True)
    results.sort(key=lambda r: r['name'])
    counts = Counter(r['status'] for r in results)
    expected = 'COMPILED' if args.compile_only else 'PASS'
    success = len(results) == len(selected) and counts[expected] == len(selected)
    report = {'version': 1, 'runtime': str(runtime), 'fixtures': str(fixtures),
              'mode': 'compile-only' if args.compile_only else 'full-aot-execute',
              'startedAt': started_at, 'seconds': round(time.monotonic() - started, 4),
              'jobs': args.jobs, 'timeoutSeconds': args.timeout,
              'compileTimeoutSeconds': args.compile_timeout,
              'total': len(selected), 'counts': dict(sorted(counts.items())),
              'success': success, 'results': results}
    text = json.dumps(report, ensure_ascii=False, indent=2) + '\n'
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(text, encoding='utf-8')
    sys.stdout.write(text)
    return 0 if success else 1


if __name__ == '__main__':
    raise SystemExit(main())
