"""No AWS account, boto3 installation, Docker or compiler needed."""
import importlib.util
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import types
import unittest
from unittest.mock import Mock, patch
import zipfile

spec = importlib.util.spec_from_file_location('web_aot_handler', Path(__file__).with_name('handler.py'))
worker = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = worker
spec.loader.exec_module(worker)

ENV = {'XYO_WEB_AOT_BUCKET': 'test-build-bucket'}
EVENT = {'inputKey': 'web-aot/input/example.sb3', 'jobId': 'job-123'}


class WorkerTests(unittest.TestCase):
    def setUp(self):
        self.settings = worker.Settings.from_env(ENV)
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.work = Path(self.temp.name)

    def test_configuration_defaults(self):
        self.assertEqual(self.settings.timeout, 240)
        self.assertEqual(self.settings.max_input, 0)
        self.assertEqual(self.settings.max_output, 0)
        self.assertEqual(self.settings.max_files, 0)

    def test_bad_configuration(self):
        for updates in ({'XYO_WEB_AOT_BUCKET': ''},
                        {'XYO_WEB_AOT_INPUT_PREFIX': ''},
                        {'XYO_WEB_AOT_OUTPUT_PREFIX': 'web-aot/input/child/'},
                        {'XYO_WEB_AOT_INPUT_PREFIX': '../input/'},
                        {'XYO_WEB_AOT_MAX_INPUT_BYTES': '-1'},
                        {'XYO_WEB_AOT_MAX_OUTPUT_BYTES': '1.5'},
                        {'XYO_WEB_AOT_MAX_ZIP_ENTRIES': '１２'},
                        {'XYO_WEB_AOT_MAX_BUNDLE_BYTES': True},
                        {'XYO_WEB_AOT_BUILD_TIMEOUT': '841'},
                        {'XYO_WEB_AOT_BUILD_TIMEOUT': 'nan'}):
            with self.subTest(updates=updates), self.assertRaises(ValueError):
                worker.Settings.from_env({**ENV, **updates})

    def test_optional_policy_caps_have_no_fixed_ceiling(self):
        for name in worker.LIMIT_ENV_NAMES:
            with self.subTest(name=name):
                worker.Settings.from_env({**ENV, name: '0'})
                worker.Settings.from_env({**ENV, name: str(10 * 1024**3)})
        configured = worker.Settings.from_env({**ENV,
            'XYO_WEB_AOT_MAX_INPUT_BYTES': str(100 * 1024**2),
            'XYO_WEB_AOT_MAX_OUTPUT_BYTES': str(4 * 1024**3),
            'XYO_WEB_AOT_MAX_OUTPUT_FILES': '200000'})
        self.assertEqual(configured.max_input, 100 * 1024**2)
        self.assertEqual(configured.max_output, 4 * 1024**3)
        self.assertEqual(configured.max_files, 200000)

    def test_valid_event(self):
        self.assertEqual(worker.validate_event(EVENT, self.settings),
                         (EVENT['inputKey'], EVENT['jobId']))

    def test_invalid_events(self):
        events = [None, [], {}, {**EVENT, 'command': 'touch /tmp/pwned'},
                  {**EVENT, 'url': 'https://example.com'}, {**EVENT, 'bucket': 'elsewhere'}]
        for key in ('outside/a.sb3', 'web-aot/input-evil/a.sb3',
                    'web-aot/input/../a.sb3', 'web-aot/input//a.sb3',
                    'web-aot/input/./a.sb3', 'web-aot/input/a\\b.sb3',
                    'web-aot/input/a\n.sb3', 'https://example.com/a.sb3',
                    'web-aot/input/a.zip', 123):
            events.append({**EVENT, 'inputKey': key})
        for job in ('../x', 'a/b', '', 'a' * 65, 'x;echo yes', 'é', None):
            events.append({**EVENT, 'jobId': job})
        for event in events:
            with self.subTest(event=event), self.assertRaises(ValueError):
                worker.validate_event(event, self.settings)

    def test_download(self):
        body = io.BytesIO(b'abc')
        s3 = Mock()
        s3.get_object.return_value = {'Body': body, 'ContentLength': 3}
        dest = self.work / 'input.sb3'
        worker.download(s3, self.settings, EVENT['inputKey'], dest)
        self.assertEqual(dest.read_bytes(), b'abc')
        self.assertTrue(body.closed)
        s3.get_object.assert_called_once_with(Bucket='test-build-bucket', Key=EVENT['inputKey'])

    def test_download_over_50_mib_is_streamed_without_default_cap(self):
        class GeneratedBody:
            def __init__(self, size):
                self.remaining = size
                self.max_requested = 0
                self.closed = False

            def read(self, size):
                self.max_requested = max(self.max_requested, size)
                count = min(size, self.remaining)
                self.remaining -= count
                return b'x' * count

            def close(self):
                self.closed = True

        size = 51 * 1024**2 + 1
        body = GeneratedBody(size)
        s3 = Mock()
        s3.get_object.return_value = {'Body': body, 'ContentLength': size}
        dest = self.work / 'large.sb3'
        worker.download(s3, self.settings, EVENT['inputKey'], dest)
        self.assertEqual(dest.stat().st_size, size)
        self.assertLessEqual(body.max_requested, 1024 * 1024)
        self.assertTrue(body.closed)

    def test_unlimited_download_still_rejects_empty_or_bad_metadata(self):
        for declared, data in [(0, b''), (-1, b'x'), (True, b'x'),
                               (1.0, b'x'), (None, b'x'),
                               (3, b'ab'), (3, b'abcd')]:
            with self.subTest(declared=declared, data=data):
                body = io.BytesIO(data)
                s3 = Mock()
                s3.get_object.return_value = {'Body': body, 'ContentLength': declared}
                with tempfile.TemporaryDirectory() as temp, self.assertRaises(worker.BuildError):
                    worker.download(s3, self.settings, EVENT['inputKey'], Path(temp) / 'input.sb3')
                self.assertTrue(body.closed)

    def test_download_size_failures_close_body(self):
        small = worker.Settings.from_env({**ENV, 'XYO_WEB_AOT_MAX_INPUT_BYTES': '3'})
        for declared, data in [(4, b'abcd'), (0, b''), (None, b'a'),
                               (3, b'abcd'), (3, b'ab'), (True, b'a')]:
            body = io.BytesIO(data)
            s3 = Mock()
            s3.get_object.return_value = {'Body': body, 'ContentLength': declared}
            with self.subTest(declared=declared, data=data):
                with tempfile.TemporaryDirectory() as temp, self.assertRaises(worker.BuildError):
                    worker.download(s3, small, EVENT['inputKey'], Path(temp) / 'input.sb3')
                self.assertTrue(body.closed)

    def test_fixed_command_and_no_credentials(self):
        process = Mock(pid=12345)
        process.wait.return_value = 0
        popen = Mock()
        popen.return_value.__enter__ = Mock(return_value=process)
        popen.return_value.__exit__ = Mock(return_value=False)
        with patch.object(worker.subprocess, 'Popen', popen), \
             patch.object(worker.os, 'killpg') as kill, \
             patch.dict(os.environ, {'AWS_SECRET_ACCESS_KEY': 'secret',
                                     'XYO_COMPILER_COMMAND': 'evil',
                                      'XYO_WEB_AOT_MAX_INPUT_BYTES': '0',
                                      'XYO_WEB_AOT_MAX_EXPANDED_BYTES': '123456',
                                      'XYO_WEB_AOT_MAX_PROJECT_JSON_BYTES': '0'}):
            worker.compile_project(self.work / 'input.sb3', self.work / 'output', self.work, 7)
        args, kwargs = popen.call_args
        self.assertEqual(args[0], ['python3', '/opt/xyo/tools/web-aot/build.py',
                                  '--input', str(self.work / 'input.sb3'),
                                  '--output', str(self.work / 'output'),
                                  '--runtime', '/opt/xyo/runtime', '--timeout', '7'])
        self.assertIs(kwargs['shell'], False)
        self.assertTrue(kwargs['start_new_session'])
        self.assertNotIn('AWS_SECRET_ACCESS_KEY', kwargs['env'])
        self.assertNotIn('XYO_COMPILER_COMMAND', kwargs['env'])
        self.assertEqual(kwargs['env']['XYO_WEB_AOT_MAX_INPUT_BYTES'], '0')
        self.assertEqual(kwargs['env']['XYO_WEB_AOT_MAX_EXPANDED_BYTES'], '123456')
        self.assertEqual(kwargs['env']['XYO_WEB_AOT_MAX_PROJECT_JSON_BYTES'], '0')
        process.wait.assert_any_call(timeout=7)
        kill.assert_called_once_with(12345, worker.signal.SIGKILL)

    def test_compiler_failures_cleanup_process_group(self):
        for result in (3, subprocess.TimeoutExpired('compiler', 1)):
            process = Mock(pid=12345)
            process.wait.side_effect = [result, 0]
            popen = Mock()
            popen.return_value.__enter__ = Mock(return_value=process)
            popen.return_value.__exit__ = Mock(return_value=False)
            with self.subTest(result=result), patch.object(worker.subprocess, 'Popen', popen), \
                 patch.object(worker.os, 'killpg') as kill, self.assertRaises(worker.BuildError):
                worker.compile_project(self.work / 'input.sb3', self.work / 'output', self.work, 1)
            kill.assert_called_once()

    def test_zip_contents(self):
        output = self.work / 'output'
        (output / 'assets').mkdir(parents=True)
        (output / 'index.html').write_text('hello')
        (output / 'assets' / 'runtime.wasm').write_bytes(b'\x00asm')
        archive = self.work / 'bundle.zip'
        worker.package(output, archive, self.settings)
        with zipfile.ZipFile(archive) as z:
            self.assertEqual(z.namelist(), ['assets/runtime.wasm', 'index.html'])
            self.assertEqual(z.read('assets/runtime.wasm'), b'\x00asm')

    def test_output_over_200_mib_has_no_default_cap(self):
        output = self.work / 'output'
        output.mkdir()
        size = 201 * 1024**2
        # Sparse source + mocked ZIP writes test both size checks without
        # allocating/compressing 201 MiB just to verify the policy branch.
        with (output / 'large.wasm').open('wb') as stream:
            stream.truncate(size)
        archive = Mock()
        archive.stat.return_value.st_size = size
        with patch.object(worker.zipfile, 'ZipFile') as zipper:
            worker.package(output, archive, self.settings)
        zipper.return_value.__enter__.return_value.write.assert_called_once()
        zipper.assert_called_once_with(archive, 'x', compression=zipfile.ZIP_DEFLATED)

    def test_reject_symlinks_and_special_files(self):
        output = self.work / 'output'
        output.mkdir()
        (output / 'link').symlink_to('/etc/passwd')
        with self.assertRaises(worker.BuildError):
            worker.package(output, self.work / 'bundle.zip', self.settings)
        (output / 'link').unlink()
        os.mkfifo(output / 'fifo')
        with self.assertRaises(worker.BuildError):
            worker.package(output, self.work / 'bundle.zip', self.settings)

    def test_missing_empty_and_oversize_output(self):
        output = self.work / 'output'
        with self.assertRaises(worker.BuildError):
            worker.package(output, self.work / 'bundle.zip', self.settings)
        output.mkdir()
        with self.assertRaises(worker.BuildError):
            worker.package(output, self.work / 'bundle.zip', self.settings)
        (output / 'one').write_bytes(b'1234')
        settings = worker.Settings.from_env({**ENV, 'XYO_WEB_AOT_MAX_OUTPUT_BYTES': '3'})
        with self.assertRaises(worker.BuildError):
            worker.package(output, self.work / 'bundle.zip', settings)

    def test_zip_overhead_counts_toward_limit(self):
        output = self.work / 'output'
        output.mkdir()
        (output / 'one').write_bytes(b'x')
        settings = worker.Settings.from_env({**ENV, 'XYO_WEB_AOT_MAX_OUTPUT_BYTES': '100'})
        with self.assertRaises(worker.BuildError):
            worker.package(output, self.work / 'bundle.zip', settings)

    def test_invalid_event_before_s3_client_creation(self):
        with patch.dict(os.environ, ENV, clear=True), self.assertRaises(ValueError):
            worker.lambda_handler({**EVENT, 'url': 'https://example.com'}, None)

    def test_file_count_limit(self):
        output = self.work / 'output'
        output.mkdir()
        (output / 'one').touch()
        (output / 'two').touch()
        settings = worker.Settings.from_env({**ENV, 'XYO_WEB_AOT_MAX_OUTPUT_FILES': '1'})
        with self.assertRaises(worker.BuildError):
            worker.package(output, self.work / 'bundle.zip', settings)

    def invoke(self, compiler, s3=None, context=None):
        if s3 is None:
            s3 = Mock()
            s3.get_object.side_effect = lambda **kw: {'Body': io.BytesIO(b'sb3'), 'ContentLength': 3}
        boto3 = types.ModuleType('boto3')
        boto3.client = Mock(return_value=s3)
        botocore = types.ModuleType('botocore')
        config = types.ModuleType('botocore.config')
        config.Config = Mock()
        with patch.dict(sys.modules, {'boto3': boto3, 'botocore': botocore,
                                     'botocore.config': config}), \
             patch.dict(os.environ, ENV, clear=True), \
             patch.object(worker, 'compile_project', side_effect=compiler):
            result = worker.lambda_handler(EVENT, context)
        return result, s3

    def test_invoke_and_temp_isolation(self):
        works = []
        uploads = []

        def compile_fake(source, output, work, timeout):
            self.assertEqual(source.read_bytes(), b'sb3')
            self.assertFalse(output.exists())
            works.append(work)
            output.mkdir()
            (output / 'index.html').write_text('web')

        s3 = Mock()
        s3.get_object.side_effect = lambda **kw: {'Body': io.BytesIO(b'sb3'), 'ContentLength': 3}

        def upload(path, bucket, key, **kwargs):
            self.assertEqual(bucket, ENV['XYO_WEB_AOT_BUCKET'])
            self.assertEqual(key, 'web-aot/output/job-123.zip')
            with zipfile.ZipFile(path) as z:
                uploads.append(z.read('index.html'))

        s3.upload_file.side_effect = upload
        for _ in range(2):
            result, _ = self.invoke(compile_fake, s3)
            self.assertEqual(result['outputKey'], 'web-aot/output/job-123.zip')
            self.assertGreater(result['sizeBytes'], 0)
        self.assertNotEqual(works[0], works[1])
        self.assertTrue(all(not p.exists() for p in works))
        self.assertEqual(uploads, [b'web', b'web'])

    def test_invoke_failure_never_uploads(self):
        s3 = Mock()
        s3.get_object.return_value = {'Body': io.BytesIO(b'sb3'), 'ContentLength': 3}
        with self.assertRaises(worker.BuildError):
            self.invoke(Mock(side_effect=worker.BuildError('no')), s3)
        s3.upload_file.assert_not_called()

    def test_context_timeout_margin(self):
        context = Mock()
        context.get_remaining_time_in_millis.return_value = 31000

        def compile_fake(source, output, work, timeout):
            self.assertEqual(timeout, 1)
            output.mkdir()
            (output / 'index.html').write_text('web')

        self.invoke(compile_fake, context=context)
        context.get_remaining_time_in_millis.return_value = 29000
        with patch.dict(os.environ, ENV, clear=True), self.assertRaises(worker.BuildError):
            worker.lambda_handler(EVENT, context)


if __name__ == '__main__':
    unittest.main()
