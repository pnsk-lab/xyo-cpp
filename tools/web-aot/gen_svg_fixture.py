#!/usr/bin/env python3
"""Generate an SB3 whose colored pixels can only come from SVG text."""
import argparse
import json
from pathlib import Path
import zipfile

SVG_TEXT = '''<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">
  <rect x="0" y="0" width="480" height="360" fill="white"/>
  <text x="20" y="60" font-size="40" font-family="sans-serif" font-weight="bold" fill="#ff0000">SVG TEXT</text>
  <text font-size="32" font-family="sans-serif" fill="#0000ff"><tspan x="20" y="120">two lines</tspan><tspan x="20" y="160">second line</tspan></text>
  <text x="20" y="220" font-size="36" font-family="sans-serif" fill="#008000">日本語テキスト</text>
</svg>'''


def generate_sb3(path: Path, stamp=False):
    blocks = {
        'hat': {'opcode': 'event_whenflagclicked', 'next': 'set', 'parent': None,
                'inputs': {}, 'fields': {}, 'shadow': False, 'topLevel': True},
        'set': {'opcode': 'data_setvariableto', 'next': 'add', 'parent': 'hat',
                'inputs': {'VALUE': [1, [4, '42']]}, 'fields': {'VARIABLE': ['v', 'v']},
                'shadow': False, 'topLevel': False},
        'add': {'opcode': 'data_addtolist', 'next': None, 'parent': 'set',
                'inputs': {'ITEM': [3, [12, 'v', 'v'], [4, '0']]},
                'fields': {'LIST': ['output', 'out']}, 'shadow': False, 'topLevel': False},
    }
    stage = {'isStage': True, 'name': 'Stage', 'variables': {'v': ['v', 0]},
             'lists': {'out': ['output', []]}, 'broadcasts': {}, 'blocks': blocks,
             'comments': {}, 'currentCostume': 0,
             'costumes': [{'name': 'SVG text', 'assetId': 'svg-text',
                           'md5ext': 'svg-text.svg', 'dataFormat': 'svg',
                           'bitmapResolution': 1, 'rotationCenterX': 240,
                           'rotationCenterY': 180}],
             'sounds': [], 'volume': 100, 'layerOrder': 0, 'tempo': 60,
             'videoTransparency': 50, 'videoState': 'on', 'textToSpeechLanguage': None}
    project = {'targets': [stage], 'monitors': [], 'extensions': [],
               'meta': {'semver': '3.0.0', 'agent': 'xyo SVG text regression'}}
    if stamp:
        # Only the sprite has colored content. Stamp then hide it, so pixels
        # left on screen must come from the CPU pen consumer of Skin::px.
        sprite = dict(stage)
        sprite.update(isStage=False, name='SVG stamp', variables={}, lists={},
                      x=0, y=0, visible=True, size=100, direction=90,
                      draggable=False, rotationStyle='all around', layerOrder=1)
        blocks['add']['next'] = 'stamp'
        blocks['stamp'] = {'opcode': 'pen_stamp', 'next': 'hide', 'parent': 'add',
                           'inputs': {}, 'fields': {}, 'shadow': False, 'topLevel': False}
        blocks['hide'] = {'opcode': 'looks_hide', 'next': None, 'parent': 'stamp',
                          'inputs': {}, 'fields': {}, 'shadow': False, 'topLevel': False}
        stage['blocks'] = {}
        stage['costumes'] = []
        project['targets'].append(sprite)
        project['extensions'] = ['pen']
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, 'x', compression=zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('project.json', json.dumps(project, ensure_ascii=False))
        archive.writestr('svg-text.svg', SVG_TEXT)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path, help='New .sb3 file (never overwritten)')
    parser.add_argument('--stamp', action='store_true', help='Stamp the SVG sprite then hide it')
    args = parser.parse_args()
    generate_sb3(args.output, stamp=args.stamp)
