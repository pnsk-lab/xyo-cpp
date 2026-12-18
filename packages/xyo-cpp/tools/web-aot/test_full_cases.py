"""Full-AOT control/call continuations; enable XYO_WEB_AOT_TEST_RUNTIME.

Uses the existing interpreter-vs-AOT harness and fixed local Wasm runtime.
No AWS operations. These cases require the new full-aot-v1 runtime assets.
"""
import json
import os
import unittest

import test_cases as cases


@unittest.skipUnless(os.environ.get('XYO_WEB_AOT_TEST_RUNTIME'),
                     'set XYO_WEB_AOT_TEST_RUNTIME for full-AOT regressions')
class FullAotCases(unittest.TestCase):
    def parity(self, targets, expected):
        return cases.RealWasmCases.parity(self, targets, expected)

    def test_nonwarp_recursive_procedure_wait_and_argument_restore(self):
        b, lit, ref = cases.block, cases.literal, cases.ref
        mutation = {'tagName': 'mutation', 'children': [], 'proccode': 'count %s',
                    'argumentids': json.dumps(['arg-n']), 'warp': 'false'}
        blocks = {
            'hat': b('event_whenflagclicked', 'init', top=True),
            'init': cases.set_v(lit(0), 'call'),
            'call': b('procedures_call', 'final', {'arg-n': lit(3)}),
            'final': cases.append(cases.variable()),
            'def': b('procedures_definition', 'if', {'custom_block': ref('prototype')}, top=True),
            'prototype': b('procedures_prototype', inputs={'arg-n': [1, 'arg-shadow']}),
            'arg-shadow': b('argument_reporter_string_number', fields={'VALUE': ['n', None]}),
            'if': b('control_if', 'unwind', {'CONDITION': ref('gt'), 'SUBSTACK': ref('inc')}),
            'gt': b('operator_gt', inputs={'OPERAND1': ref('arg-cond'), 'OPERAND2': lit(0)}),
            'arg-cond': b('argument_reporter_string_number', fields={'VALUE': ['n', None]}),
            'inc': cases.change_v(1, 'wait'),
            'wait': b('control_wait', 'recurse', {'DURATION': lit(0)}),
            'recurse': b('procedures_call', inputs={'arg-n': ref('sub')}),
            'sub': b('operator_subtract', inputs={'NUM1': ref('arg-sub'), 'NUM2': lit(1)}),
            'arg-sub': b('argument_reporter_string_number', fields={'VALUE': ['n', None]}),
            'unwind': cases.append(ref('arg-unwind')),
            'arg-unwind': b('argument_reporter_string_number', fields={'VALUE': ['n', None]}),
        }
        for name in ('call', 'recurse'):
            blocks[name]['mutation'] = dict(mutation)
        blocks['prototype']['mutation'] = dict(mutation,
            argumentnames=json.dumps(['n']), argumentdefaults=json.dumps(['']))
        blocks['prototype']['shadow'] = True
        blocks['arg-shadow']['shadow'] = True
        self.parity([cases.target(blocks)], ['0', '1', '2', '3', '3'])

    def test_branch_wait_inside_repeat_preserves_string_effect_order(self):
        b, lit, ref = cases.block, cases.literal, cases.ref
        blocks = {
            'hat': b('event_whenflagclicked', 'init', top=True),
            'init': cases.set_v(lit(0), 'repeat'),
            'repeat': b('control_repeat', 'final', {'TIMES': lit(3), 'SUBSTACK': ref('if')}),
            'if': b('control_if_else', 'inc', {'CONDITION': ref('equals'),
                'SUBSTACK': ref('even'), 'SUBSTACK2': ref('wait')}),
            'equals': b('operator_equals', inputs={'OPERAND1': ref('mod'), 'OPERAND2': lit(0)}),
            'mod': b('operator_mod', inputs={'NUM1': cases.variable(), 'NUM2': lit(2)}),
            'even': cases.append(ref('evenjoin')),
            'evenjoin': b('operator_join', inputs={'STRING1': lit('even:'), 'STRING2': cases.variable()}),
            'wait': b('control_wait', 'odd', {'DURATION': lit(0)}),
            'odd': cases.append(ref('oddjoin')),
            'oddjoin': b('operator_join', inputs={'STRING1': lit('odd:'), 'STRING2': cases.variable()}),
            'inc': cases.change_v(1),
            'final': cases.append(cases.variable()),
        }
        self.parity([cases.target(blocks)], ['even:0', 'odd:1', 'even:2', '3'])


if __name__ == '__main__':
    unittest.main()
