import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import warnings
import zipfile

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('web_aot_build', HERE / 'build.py')
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)


def fixture(path, fallback=False, loop=False):
    blocks = {
        'hat': {'opcode': 'event_whenflagclicked', 'next': 'set', 'parent': None,
                'inputs': {}, 'fields': {}, 'shadow': False, 'topLevel': True},
        'set': {'opcode': 'data_setvariableto', 'next': 'repeat' if loop else 'add', 'parent': 'hat',
                'inputs': {'VALUE': [1, [4, '40']]}, 'fields': {'VARIABLE': ['v', 'v']},
                'shadow': False, 'topLevel': False},
        'add': {'opcode': 'data_addtolist', 'next': 'say' if fallback else None,
                'parent': 'change' if loop else 'set',
                'inputs': {'ITEM': [3, [12, 'v', 'v'], [4, '0']]},
                'fields': {'LIST': ['output', 'out']}, 'shadow': False, 'topLevel': False},
    }
    if not loop:
        blocks['set']['inputs']['VALUE'] = [1, [4, '42']]
    else:
        blocks['repeat'] = {'opcode': 'control_repeat', 'next': 'add', 'parent': 'set',
                            'inputs': {'TIMES': [1, [4, '2']], 'SUBSTACK': [2, 'change']},
                            'fields': {}, 'shadow': False, 'topLevel': False}
        blocks['change'] = {'opcode': 'data_changevariableby', 'next': None, 'parent': 'repeat',
                            'inputs': {'VALUE': [1, [4, '1']]}, 'fields': {'VARIABLE': ['v', 'v']},
                            'shadow': False, 'topLevel': False}
    if fallback:
        blocks['say'] = {'opcode': 'looks_say', 'next': 'tail', 'parent': 'add',
                         'inputs': {'MESSAGE': [1, [10, 'fallback-ok']]}, 'fields': {},
                         'shadow': False, 'topLevel': False}
        blocks['tail'] = {'opcode': 'data_addtolist', 'next': None, 'parent': 'say',
                          'inputs': {'ITEM': [1, [10, 'fallback-ok']]},
                          'fields': {'LIST': ['output', 'out']}, 'shadow': False, 'topLevel': False}
    project = {'targets': [{'isStage': True, 'name': 'Stage', 'variables': {'v': ['v', 0]},
                           'lists': {'out': ['output', []]}, 'broadcasts': {}, 'blocks': blocks,
                           'comments': {}, 'currentCostume': 0, 'costumes': [], 'sounds': [],
                           'volume': 100, 'layerOrder': 0, 'tempo': 60,
                           'videoTransparency': 50, 'videoState': 'on', 'textToSpeechLanguage': None}],
               'monitors': [], 'extensions': [], 'meta': {'semver': '3.0.0'}}
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('project.json', json.dumps(project))


class InputTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.sb3 = self.root / 'project.sb3'
        fixture(self.sb3)
        # Unit tests isolate optional deployment policies from the host shell.
        policy_env = patch.dict(os.environ, build.Limits().to_env())
        policy_env.start()
        self.addCleanup(policy_env.stop)

    def test_valid(self):
        build.validate_sb3(self.sb3)

    def test_not_zip(self):
        self.sb3.write_text('bad')
        with self.assertRaises(zipfile.BadZipFile):
            build.validate_sb3(self.sb3)

    def test_missing_project(self):
        with zipfile.ZipFile(self.sb3, 'w') as z:
            z.writestr('other', 'x')
        with self.assertRaisesRegex(ValueError, 'project.json'):
            build.validate_sb3(self.sb3)

    def test_duplicate(self):
        with warnings.catch_warnings():
            warnings.simplefilter('ignore')
            with zipfile.ZipFile(self.sb3, 'a') as z:
                z.writestr('project.json', '{}')
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            build.validate_sb3(self.sb3)

    def test_size_bound(self):
        with self.assertRaisesRegex(ValueError, 'input SB3 bytes.*configured limit'):
            build.validate_sb3(self.sb3, build.Limits(max_input_bytes=1))

    def test_expanded_bound(self):
        with self.assertRaisesRegex(ValueError, 'expanded.*configured limit'):
            build.validate_sb3(self.sb3, build.Limits(max_expanded_bytes=1))

    def test_environment_policy_is_applied(self):
        with patch.dict(os.environ, {'XYO_WEB_AOT_MAX_INPUT_BYTES': '1'}):
            with self.assertRaisesRegex(ValueError, 'input SB3 bytes.*configured limit'):
                build.validate_sb3(self.sb3)

    def test_empty_input_rejected_without_policy_cap(self):
        self.sb3.write_bytes(b'')
        with self.assertRaisesRegex(ValueError, 'empty'):
            build.validate_sb3(self.sb3, build.Limits())

    def test_valid_zip_over_50_mib_is_not_rejected_by_default(self):
        # ZIP_STORED asset makes compressed AND expanded sizes exceed the old
        # 50 MiB cap. Generate in bounded chunks, not a huge resident bytes object.
        with zipfile.ZipFile(self.sb3, 'a', compression=zipfile.ZIP_STORED) as archive:
            with archive.open('large-asset.bin', 'w') as asset:
                chunk = bytes(1024 * 1024)
                for _ in range(51):
                    asset.write(chunk)
        self.assertGreater(self.sb3.stat().st_size, 50 * 1024**2)
        build.validate_sb3(self.sb3)
        build.validate_sb3(self.sb3, build.Limits(max_input_bytes=60 * 1024**2))
        with self.assertRaisesRegex(ValueError, 'input SB3 bytes.*configured limit'):
            build.validate_sb3(self.sb3, build.Limits(max_input_bytes=50 * 1024**2))

    def test_optional_zip_entry_and_project_json_limits(self):
        with zipfile.ZipFile(self.sb3, 'a') as archive:
            archive.writestr('asset', 'x')
        with self.assertRaisesRegex(ValueError, 'ZIP entries.*configured limit'):
            build.validate_sb3(self.sb3, build.Limits(max_zip_entries=1))
        with self.assertRaisesRegex(ValueError, 'project.json bytes.*configured limit'):
            build.validate_sb3(self.sb3, build.Limits(max_project_json_bytes=1))
        build.validate_sb3(self.sb3, build.Limits(max_zip_entries=2))

    def test_optional_target_limit(self):
        with zipfile.ZipFile(self.sb3) as archive:
            project = json.loads(archive.read('project.json'))
        project['targets'].append(dict(project['targets'][0]))
        with zipfile.ZipFile(self.sb3, 'w') as archive:
            archive.writestr('project.json', json.dumps(project))
        build.validate_sb3(self.sb3, build.Limits())
        with self.assertRaisesRegex(ValueError, 'targets.*configured limit'):
            build.validate_sb3(self.sb3, build.Limits(max_targets=1))

    def test_invalid_targets(self):
        with zipfile.ZipFile(self.sb3, 'w') as z:
            z.writestr('project.json', '{"targets": false}')
        with self.assertRaisesRegex(ValueError, 'invalid'):
            build.validate_sb3(self.sb3)

    def runtime(self):
        runtime = self.root / 'runtime'
        runtime.mkdir()
        for name in build.FILES:
            (runtime / name).write_bytes(b'fake test runtime')
        manifest = {'version': 1, 'aotFormat': 'full-aot-v1', 'svgRasterizer': 'browser-v1',
                    'files': {n: build.sha256(runtime / n) for n in build.FILES}}
        (runtime / 'runtime.json').write_text(json.dumps(manifest))
        return runtime

    def test_runtime_mismatch(self):
        runtime = self.runtime()
        (runtime / 'browser.wasm').write_bytes(b'mismatch')
        with self.assertRaisesRegex(ValueError, 'integrity'):
            build.validate_runtime(runtime)

    def test_existing_output_rejected(self):
        with self.assertRaisesRegex(ValueError, 'new directory'):
            build.build(self.sb3, self.root, self.root)

    def test_failed_compile_not_published(self):
        with patch.object(subprocess, 'run', side_effect=subprocess.CalledProcessError(1, 'node')):
            with self.assertRaises(subprocess.CalledProcessError):
                build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertFalse((self.root / 'out').exists())

    @staticmethod
    def result(compiled=1, total=1, mode='full-aot', script_format='full-aot-v1'):
        return {'version': 1, 'mode': mode,
                'scripts': {f'0:hat{i}': {'code': {'format': script_format}}
                            for i in range(compiled)},
                'compiledScripts': compiled, 'totalScripts': total}

    def fake_compiler(self, result):
        def fake(command, **kwargs):
            Path(command[-1]).write_text(json.dumps(result))
        return patch.object(subprocess, 'run', side_effect=fake)

    def test_zero_compiled_nonempty_project_rejected(self):
        with self.fake_compiler(self.result(compiled=0, total=1)):
            with self.assertRaisesRegex(ValueError, 'full AOT requires every script'):
                build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertFalse((self.root / 'out').exists())

    def test_partial_compilation_rejected(self):
        with self.fake_compiler(self.result(compiled=1, total=2)):
            with self.assertRaisesRegex(ValueError, 'full AOT requires every script'):
                build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertFalse((self.root / 'out').exists())

    def test_interpreter_mode_rejected_even_with_equal_counts(self):
        with self.fake_compiler(self.result(mode='hybrid-aot')):
            with self.assertRaisesRegex(ValueError, 'full AOT requires every script'):
                build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertFalse((self.root / 'out').exists())

    def test_hybrid_script_format_rejected(self):
        with self.fake_compiler(self.result(script_format='hybrid-aot-v1')):
            with self.assertRaisesRegex(ValueError, 'non-full-AOT'):
                build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertFalse((self.root / 'out').exists())

    def test_full_compilation_publishes_no_compiler_assets(self):
        with self.fake_compiler(self.result()):
            report = build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertEqual(report['mode'], 'full-aot')
        self.assertEqual(report['compiledScripts'], report['totalScripts'])
        self.assertEqual(report['fallbackScripts'], 0)
        self.assertEqual(len(report['files']), 5)
        self.assertIn('svg.json', report['files'])
        self.assertIn('xyoPrepareSvgAssets', (self.root / 'out' / 'player.js').read_text())
        self.assertFalse((self.root / 'out' / 'compiler.js').exists())
        self.assertFalse((self.root / 'out' / 'compiler.wasm').exists())

    def test_empty_project_is_a_valid_full_aot_app(self):
        with zipfile.ZipFile(self.sb3, 'w') as archive:
            archive.writestr('project.json', '{"targets": []}')
        with self.fake_compiler(self.result(compiled=0, total=0)):
            report = build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertEqual(report['mode'], 'full-aot')
        self.assertEqual(report['compiledScripts'], 0)
        self.assertEqual(report['fallbackScripts'], 0)

    def test_bundle_policy_is_enforced_without_publishing(self):
        with self.fake_compiler(self.result()), patch.dict(os.environ,
                {'XYO_WEB_AOT_MAX_BUNDLE_BYTES': '1'}):
            with self.assertRaisesRegex(ValueError, 'AOT bundle bytes.*configured limit'):
                build.build(self.sb3, self.root / 'out', self.runtime())
        self.assertFalse((self.root / 'out').exists())

    def test_runtime_manifest_without_full_aot_format_rejected(self):
        runtime = self.runtime()
        manifest = json.loads((runtime / 'runtime.json').read_text())
        manifest.pop('aotFormat')
        (runtime / 'runtime.json').write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, 'invalid runtime manifest'):
            build.validate_runtime(runtime)

    def test_runtime_manifest_without_browser_svg_support_rejected(self):
        runtime = self.runtime()
        manifest = json.loads((runtime / 'runtime.json').read_text())
        manifest.pop('svgRasterizer')
        (runtime / 'runtime.json').write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, 'invalid runtime manifest'):
            build.validate_runtime(runtime)


@unittest.skipUnless(os.environ.get('XYO_WEB_AOT_TEST_RUNTIME'), 'set XYO_WEB_AOT_TEST_RUNTIME for real Wasm E2E')
class RealWasmTests(unittest.TestCase):
    def test_compile_restore_execute(self):
        runtime = Path(os.environ['XYO_WEB_AOT_TEST_RUNTIME']).resolve()
        for loop, fallback in ((False, False), (True, False), (False, True)):
            with self.subTest(loop=loop, fallback=fallback), tempfile.TemporaryDirectory() as work:
                work = Path(work)
                sb3 = work / 'p.sb3'
                fixture(sb3, loop=loop, fallback=fallback)
                output = work / 'app'
                report = build.build(sb3, output, runtime)
                self.assertEqual(report['compiledScripts'], 1)
                env = dict(os.environ, XYO_WEB_AOT=str(output / 'aot.json'),
                           XYO_JIT_MEGA='0', XYO_JIT_MODE='eager', XYO_NESTED_WASM='0')
                command = ['node', str(HERE.parents[1] / 'web/xyo-node.mjs'),
                           str(runtime / 'compiler.js'), 'run', str(output / 'project.sb3'),
                           '--frames', '5', '--print-list', 'output', '--jit=eager', '--no-mega']
                # Renamed compiler.wasm is resolved by a small fixed runner below.
                runner = work / 'run.cjs'
                runner.write_text("const create=require(process.argv[2]);create({wasmMemory:new WebAssembly.Memory({initial:256,maximum:32768}),locateFile:()=>process.argv[3],arguments:process.argv.slice(4)}).catch(e=>{if(e.name==='ExitStatus')process.exitCode=e.status;else throw e});")
                command = ['node', str(runner), str(runtime / 'compiler.js'), str(runtime / 'compiler.wasm')] + command[3:]
                result = subprocess.run(command, env=env, text=True, capture_output=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('42', result.stdout)
                self.assertIn('xyo-web-aot: loaded', result.stderr)
                if fallback:
                    self.assertIn('fallback-ok', result.stdout)


if __name__ == '__main__':
    unittest.main()
