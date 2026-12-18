"""Real Wasm AOT/interpreter parity; enabled by XYO_WEB_AOT_TEST_RUNTIME.

Uses only stdlib and a trusted local Node/runtime. No AWS or browser required.
The mixed-list case exercises transactional host/list paths, but does not claim
that a particular emitter version must take a guard bailout.
"""
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('web_aot_case_build', HERE / 'build.py')
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)


def literal(value):
    return [1, [4 if isinstance(value, (int, float)) else 10, str(value)]]


def ref(block):
    return [2, block]


def variable():
    return [3, [12, 'v', 'v'], [4, '0']]


def block(opcode, next=None, inputs=None, fields=None, top=False):
    return {'opcode': opcode, 'next': next, 'parent': None, 'inputs': inputs or {},
            'fields': fields or {}, 'shadow': False, 'topLevel': top}


def set_v(value, next=None):
    return block('data_setvariableto', next, {'VALUE': value}, {'VARIABLE': ['v', 'v']})


def change_v(value, next=None):
    return block('data_changevariableby', next, {'VALUE': literal(value)}, {'VARIABLE': ['v', 'v']})


def append(value, next=None):
    return block('data_addtolist', next, {'ITEM': value}, {'LIST': ['output', 'out']})


def target(blocks, stage=True):
    result = {'isStage': stage, 'name': 'Stage' if stage else 'Sprite',
              'variables': {'v': ['v', 0]}, 'lists': {'out': ['output', []]} if stage else {},
              'broadcasts': {'msg': 'go'} if stage else {}, 'blocks': blocks,
              'comments': {}, 'currentCostume': 0, 'costumes': [], 'sounds': [],
              'volume': 100, 'layerOrder': 0, 'tempo': 60, 'videoTransparency': 50,
              'videoState': 'on', 'textToSpeechLanguage': None}
    if not stage:
        result.update(visible=True, x=0, y=0, size=100, direction=90,
                      draggable=False, rotationStyle='all around')
    return result


@unittest.skipUnless(os.environ.get('XYO_WEB_AOT_TEST_RUNTIME'),
                     'set XYO_WEB_AOT_TEST_RUNTIME for real Wasm regression cases')
class RealWasmCases(unittest.TestCase):
    def parity(self, targets, expected):
        runtime = Path(os.environ['XYO_WEB_AOT_TEST_RUNTIME']).resolve()
        node = runtime / 'bin' / 'node'
        node = str(node) if node.is_file() else shutil.which('node')
        self.assertTrue(node, 'Node.js is required')
        with tempfile.TemporaryDirectory(prefix='xyo-aot-cases-') as temp:
            work = Path(temp)
            source, output = work / 'project.sb3', work / 'app'
            with zipfile.ZipFile(source, 'w', zipfile.ZIP_DEFLATED) as archive:
                archive.writestr('project.json', json.dumps({'targets': targets, 'monitors': [],
                    'extensions': [], 'meta': {'semver': '3.0.0'}}))
            report = build.build(source, output, runtime)
            self.assertGreater(report['compiledScripts'], 0)
            runner = work / 'run.cjs'
            runner.write_text("const create=require(process.argv[2]);create({wasmMemory:new WebAssembly.Memory({initial:256,maximum:32768}),locateFile:()=>process.argv[3],arguments:process.argv.slice(4)}).catch(e=>{if(e.name==='ExitStatus')process.exitCode=e.status;else{console.error(e);process.exitCode=1}});")
            command = [node, str(runner), str(runtime / 'compiler.js'),
                       str(runtime / 'compiler.wasm'), 'run', str(output / 'project.sb3'),
                       '--frames', '60', '--print-list', 'output', '--no-mega']
            env = dict(os.environ, XYO_JIT_MEGA='0', XYO_NESTED_WASM='0',
                       XYO_PAR='0', XYO_SEED='123', XYO_AUDIO_SYNC='1')
            env.pop('XYO_WEB_AOT', None)
            interp = subprocess.run(command + ['--jit=off'], env=env, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(interp.returncode, 0, interp.stderr)
            aot = subprocess.run(command + ['--jit=eager'],
                                 env=dict(env, XYO_WEB_AOT=str(output / 'aot.json')),
                                 text=True, capture_output=True, timeout=30)
            self.assertEqual(aot.returncode, 0, aot.stderr)
            self.assertIn('xyo-web-aot: loaded', aot.stderr)
            self.assertEqual(aot.stdout.splitlines(), interp.stdout.splitlines(), aot.stderr)
            self.assertEqual(aot.stdout.splitlines(), expected)

    def test_until_while_foreach(self):
        blocks = {
            'hat': block('event_whenflagclicked', 'init', top=True),
            'init': set_v(literal(0), 'until'),
            'until': block('control_repeat_until', 'out1', {'CONDITION': ref('gt'), 'SUBSTACK': ref('inc1')}),
            'gt': block('operator_gt', inputs={'OPERAND1': variable(), 'OPERAND2': literal(2)}),
            'inc1': change_v(1),
            'out1': append(variable(), 'while'),
            'while': block('control_while', 'out2', {'CONDITION': ref('lt'), 'SUBSTACK': ref('inc2')}),
            'lt': block('operator_lt', inputs={'OPERAND1': variable(), 'OPERAND2': literal(5)}),
            'inc2': change_v(1),
            'out2': append(variable(), 'each'),
            'each': block('control_for_each', inputs={'VALUE': literal(3), 'SUBSTACK': ref('out3')},
                          fields={'VARIABLE': ['v', 'v']}),
            'out3': append(variable()),
        }
        self.parity([target(blocks)], ['3', '5', '1', '2', '3'])

    def test_mixed_list_transaction(self):
        blocks = {
            'hat': block('event_whenflagclicked', 'init', top=True),
            'init': set_v(literal(10), 'replace'),
            'replace': block('data_replaceitemoflist', 'calculate',
                {'INDEX': literal(1), 'ITEM': literal('oops')}, {'LIST': ['mixed', 'mixed']}),
            'calculate': set_v(ref('add'), 'out'),
            'add': block('operator_add', inputs={'NUM1': ref('item'), 'NUM2': literal(42)}),
            'item': block('data_itemoflist', inputs={'INDEX': literal(1)}, fields={'LIST': ['mixed', 'mixed']}),
            'out': append(variable(), 'itemout'),
            'itemout': append(ref('item2')),
            'item2': block('data_itemoflist', inputs={'INDEX': literal(1)}, fields={'LIST': ['mixed', 'mixed']}),
        }
        stage = target(blocks)
        stage['lists']['mixed'] = ['mixed', [7, 'text', 9]]
        self.parity([stage], ['42', 'oops'])

    def test_broadcast_wait_continuation(self):
        blocks = {
            'hat': block('event_whenflagclicked', 'init', top=True),
            'init': set_v(literal(1), 'broadcast'),
            'broadcast': block('event_broadcastandwait', 'out', {'BROADCAST_INPUT': [1, [11, 'go', 'msg']]}),
            'out': append(variable()),
            'receive': block('event_whenbroadcastreceived', 'wait', fields={'BROADCAST_OPTION': ['go', 'msg']}, top=True),
            'wait': block('control_wait', 'inc', {'DURATION': literal(0)}),
            'inc': change_v(41, 'received'),
            'received': append(literal('receiver')),
        }
        self.parity([target(blocks)], ['receiver', '42'])

    def test_clone_local_variable_binding(self):
        sprite = {
            'hat': block('event_whenflagclicked', 'init', top=True),
            'init': set_v(literal(7), 'clone'),
            'clone': block('control_create_clone_of', 'mutate', {'CLONE_OPTION': ref('menu')}),
            'menu': block('control_create_clone_of_menu', fields={'CLONE_OPTION': ['_myself_', None]}),
            'mutate': set_v(literal(99)),
            'cloned': block('control_start_as_clone', 'out', top=True),
            'out': append(variable(), 'delete'),
            'delete': block('control_delete_this_clone'),
        }
        stage = target({})
        stage['variables'] = {}
        self.parity([stage, target(sprite, stage=False)], ['7'])


if __name__ == '__main__':
    unittest.main()
