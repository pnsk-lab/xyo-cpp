"""Collect referenced SVG source for browser-native rasterization.

No XML parsing, ZIP extraction, URL resolution, or global input-size caps occur
here. The browser renderer owns XML validity and its existing pixel limits.
"""
import json
import math
from pathlib import Path
import sys
import zipfile


def _scale(value):
    # Match the loader's numeric-only bitmapResolution rule, but sanitize
    # non-finite/invalid scalars instead of emitting invalid JSON numbers.
    if type(value) not in (int, float):
        resolution = 1.0
    else:
        try:
            resolution = float(value)
        except OverflowError:
            resolution = 1.0
        if not math.isfinite(resolution):
            resolution = 1.0
    resolution = max(1.0, resolution)
    # A finite resolution can overflow when doubled. Saturating only at the
    # largest representable float keeps JSON valid; this scale is still far
    # above the renderer's pixel capacity, which will reject it as before.
    return 2.0 * resolution if resolution <= sys.float_info.max / 2.0 else sys.float_info.max


def collect_svg_assets(path: Path) -> dict:
    result = {'version': 1, 'assets': []}
    with zipfile.ZipFile(path) as archive:
        try:
            project = json.loads(archive.read('project.json'))
        except (KeyError, UnicodeDecodeError, json.JSONDecodeError, zipfile.BadZipFile):
            return result
        if not isinstance(project, dict) or not isinstance(project.get('targets'), list):
            return result
        scales = {}
        for target in project['targets']:
            if not isinstance(target, dict) or not isinstance(target.get('costumes'), list):
                continue
            for costume in target['costumes']:
                # The C++ loader/renderer use exact lowercase 'svg'. ZIP names
                # remain case-sensitive and are never rewritten as file paths.
                if not isinstance(costume, dict) or costume.get('dataFormat') != 'svg':
                    continue
                name = costume.get('md5ext')
                if not isinstance(name, str) or not name:
                    asset_id = costume.get('assetId')
                    if not isinstance(asset_id, str) or not asset_id:
                        continue
                    name = asset_id + '.svg'
                scale = _scale(costume.get('bitmapResolution', 1))
                scales[name] = max(scales.get(name, 0), scale)
        for name in sorted(scales):
            try:
                source = archive.read(name).decode('utf-8')
            except (KeyError, UnicodeDecodeError, zipfile.BadZipFile, RuntimeError,
                    NotImplementedError, OSError):
                # Preserve the renderer's ordinary failed-skin behavior for
                # missing, undecodable, corrupt, or unsupported ZIP assets.
                continue
            if not source:
                continue
            result['assets'].append({'name': name, 'source': source, 'scale': scales[name]})
    return result
