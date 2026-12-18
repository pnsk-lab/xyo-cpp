"""Referenced SVG collection: pure stdlib, no browser, network, or extraction."""
import importlib.util
import json
import math
from pathlib import Path
import tempfile
import unittest
import zipfile

spec = importlib.util.spec_from_file_location('web_aot_svg_assets', Path(__file__).with_name('svg_assets.py'))
svg_assets = importlib.util.module_from_spec(spec)
spec.loader.exec_module(svg_assets)

SVG = '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 20"><text x="1" y="15">日本語<tspan fill="red">ABC</tspan></text></svg>'


class SvgAssetsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.path = self.root / 'project.sb3'

    def collect(self, targets, assets=None):
        with zipfile.ZipFile(self.path, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr('project.json', json.dumps({'targets': targets}))
            for name, source in (assets or {}).items():
                archive.writestr(name, source)
        return svg_assets.collect_svg_assets(self.path)

    @staticmethod
    def costume(name='shared.svg', resolution=1, **extra):
        return dict(dataFormat='svg', md5ext=name, bitmapResolution=resolution, **extra)

    def test_only_referenced_svg_and_source_unchanged(self):
        source = '\ufeff<?xml version="1.0"?>\n' + SVG + '\n'
        result = self.collect([{'costumes': [self.costume()]}],
                              {'shared.svg': source, 'unreferenced.svg': SVG})
        self.assertEqual(result, {'version': 1, 'assets': [
            {'name': 'shared.svg', 'source': source, 'scale': 2}]})

    def test_shared_asset_uses_max_resolution_over_all_costumes(self):
        result = self.collect([
            {'isStage': True, 'costumes': [self.costume(resolution=1), self.costume(resolution=2)]},
            {'isStage': False, 'costumes': [self.costume(resolution=3.5), self.costume(resolution=1)]},
        ], {'shared.svg': SVG})
        self.assertEqual(len(result['assets']), 1)
        self.assertEqual(result['assets'][0]['scale'], 7)

    def test_asset_id_fallback_for_absent_empty_or_nonstr_md5ext(self):
        result = self.collect([{'costumes': [
            {'dataFormat': 'svg', 'assetId': 'a'},
            {'dataFormat': 'svg', 'md5ext': '', 'assetId': 'b'},
            {'dataFormat': 'svg', 'md5ext': None, 'assetId': 'c'},
            {'dataFormat': 'svg', 'md5ext': 123, 'assetId': 'd'},
        ]}], {name + '.svg': SVG for name in 'abcd'})
        self.assertEqual([asset['name'] for asset in result['assets']],
                         ['a.svg', 'b.svg', 'c.svg', 'd.svg'])

    def test_non_svg_and_uppercase_format_are_ignored_like_loader(self):
        result = self.collect([{'costumes': [
            {'dataFormat': 'png', 'md5ext': 'png.svg'},
            {'dataFormat': 'SVG', 'md5ext': 'upper.svg'},
            {'dataFormat': None, 'md5ext': 'none.svg'},
            {'md5ext': 'missing-format.svg'},
        ]}], {name: SVG for name in ('png.svg', 'upper.svg', 'none.svg', 'missing-format.svg')})
        self.assertEqual(result['assets'], [])

    def test_asset_names_keep_case_and_zip_lookup_is_case_sensitive(self):
        result = self.collect([{'costumes': [self.costume('MiXeD.SVG'), self.costume('ONLY.svg')]}],
                              {'MiXeD.SVG': SVG, 'only.svg': SVG})
        self.assertEqual([asset['name'] for asset in result['assets']], ['MiXeD.SVG'])

    def test_missing_empty_and_bad_utf8_assets_are_skipped(self):
        result = self.collect([{'costumes': [self.costume('missing.svg'),
            self.costume('empty.svg'), self.costume('bad.svg'), self.costume('valid.svg')]}],
            {'empty.svg': b'', 'bad.svg': b'\xff\xfe', 'valid.svg': SVG})
        self.assertEqual([asset['name'] for asset in result['assets']], ['valid.svg'])

    def test_malformed_xml_is_passed_through_for_browser_validation(self):
        source = '<svg><text broken & not XML'
        result = self.collect([{'costumes': [self.costume()]}], {'shared.svg': source})
        self.assertEqual(result['assets'][0]['source'], source)

    def test_zip_unsafe_names_are_never_extracted_or_normalized(self):
        names = ['../outside.svg', '/absolute.svg', 'nested/../alias.svg']
        result = self.collect([{'costumes': [self.costume(name) for name in names]}],
                              {name: SVG for name in names})
        self.assertEqual([asset['name'] for asset in result['assets']], sorted(names))
        self.assertEqual(list(self.root.iterdir()), [self.path])
        self.assertFalse((self.root.parent / 'outside.svg').exists())

    def test_weird_scalar_metadata_is_deterministic_and_safe(self):
        values = [True, False, None, '3', [], {}, float('nan'), float('inf'),
                  -float('inf'), -10, 0, 0.5, 1, 2, 1e308, 10**400]
        targets = [None, 'target', {'costumes': None}, {'costumes': 'bad'},
                   {'costumes': [None, [], 5, 'costume'] +
                    [self.costume(f'{i}.svg', resolution=value) for i, value in enumerate(values)]}]
        result = self.collect(targets, {f'{i}.svg': SVG for i in range(len(values))})
        by_name = {asset['name']: asset for asset in result['assets']}
        for i, value in enumerate(values):
            self.assertTrue(math.isfinite(by_name[f'{i}.svg']['scale']))
            if i == 13:
                self.assertEqual(by_name[f'{i}.svg']['scale'], 4)
            elif i == 14:
                self.assertGreater(by_name[f'{i}.svg']['scale'], 1e308)
            else:
                self.assertEqual(by_name[f'{i}.svg']['scale'], 2)
        json.dumps(result, allow_nan=False)
        self.assertEqual(svg_assets.collect_svg_assets(self.path), result)

    def test_bad_asset_identity_types_are_ignored(self):
        result = self.collect([{'costumes': [
            {'dataFormat': 'svg'}, {'dataFormat': 'svg', 'assetId': ''},
            {'dataFormat': 'svg', 'assetId': False},
            {'dataFormat': 'svg', 'assetId': []},
            {'dataFormat': 'svg', 'md5ext': {}, 'assetId': None},
        ]}], {'.svg': SVG})
        self.assertEqual(result['assets'], [])

    def test_project_scalar_or_missing_targets_returns_empty_manifest(self):
        for project in (None, False, [], 'x', {}, {'targets': None}, {'targets': 'x'}):
            with self.subTest(project=project):
                with zipfile.ZipFile(self.path, 'w') as archive:
                    archive.writestr('project.json', json.dumps(project))
                self.assertEqual(svg_assets.collect_svg_assets(self.path), {'version': 1, 'assets': []})

    def test_invalid_or_missing_project_metadata_returns_empty_manifest(self):
        for source in (None, '{invalid JSON', b'\xff'):
            with self.subTest(source=source):
                with zipfile.ZipFile(self.path, 'w') as archive:
                    if source is not None:
                        archive.writestr('project.json', source)
                self.assertEqual(svg_assets.collect_svg_assets(self.path), {'version': 1, 'assets': []})

    def test_no_source_size_cap_or_external_resource_resolution(self):
        source = SVG + '<!--' + 'x' * (2 * 1024 * 1024) + '-->' + \
            '<image href="https://example.invalid/never-fetch.svg"/>'
        result = self.collect([{'costumes': [self.costume()]}], {'shared.svg': source})
        self.assertEqual(result['assets'][0]['source'], source)


if __name__ == '__main__':
    unittest.main()
