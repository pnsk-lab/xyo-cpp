"""Authenticated direct-invoke S3 -> Web AOT -> S3 worker (not an HTTP API)."""
from dataclasses import dataclass
import os
from pathlib import Path
import re
import signal
import stat
import subprocess
import tempfile
import zipfile


class BuildError(RuntimeError):
    """A rejected input or unsuccessful build; no output is uploaded."""


def _positive_int(env, name, default, maximum):
    value = env.get(name, str(default))
    if not isinstance(value, str) or not value.isascii() or not value.isdecimal():
        raise ValueError(f"invalid {name}")
    result = int(value)
    if not 1 <= result <= maximum:
        raise ValueError(f"invalid {name}")
    return result


def _optional_limit(env, name):
    """A policy limit, not a platform capability: zero means unlimited."""
    value = env.get(name, '0')
    if not isinstance(value, str) or not value.isascii() or not value.isdecimal():
        raise ValueError(f"invalid {name}")
    return int(value)


# Trusted image/deployment policy only; never copy arbitrary event/env flags.
# Keep this allowlist in sync with tools/web-aot/limits.py. The Lambda module
# intentionally stays importable without the exporter directory on sys.path.
LIMIT_ENV_NAMES = (
    'XYO_WEB_AOT_MAX_INPUT_BYTES', 'XYO_WEB_AOT_MAX_OUTPUT_BYTES',
    'XYO_WEB_AOT_MAX_OUTPUT_FILES', 'XYO_WEB_AOT_MAX_EXPANDED_BYTES',
    'XYO_WEB_AOT_MAX_ZIP_ENTRIES', 'XYO_WEB_AOT_MAX_PROJECT_JSON_BYTES',
    'XYO_WEB_AOT_MAX_TARGETS', 'XYO_WEB_AOT_MAX_BUNDLE_BYTES',
)


def _key(value):
    # S3 keys aren't filesystem paths, but deliberately accept only unambiguous paths.
    return (isinstance(value, str) and 0 < len(value.encode('utf-8')) <= 1024
            and not value.startswith('/') and '\\' not in value
            and not any(ord(c) < 32 or ord(c) == 127 for c in value)
            and all(part not in ('', '.', '..') for part in value.split('/')))


def _prefix(value):
    if not isinstance(value, str) or not value.endswith('/') or not _key(value[:-1]):
        raise ValueError('prefix must be a nonempty relative S3 key ending in /')
    return value


@dataclass(frozen=True)
class Settings:
    bucket: str
    input_prefix: str
    output_prefix: str
    max_input: int
    max_output: int
    max_files: int
    timeout: int

    @classmethod
    def from_env(cls, env):
        bucket = env.get('XYO_WEB_AOT_BUCKET', '')
        if not re.fullmatch(r'[a-z0-9][a-z0-9.-]{1,61}[a-z0-9]', bucket):
            raise ValueError('XYO_WEB_AOT_BUCKET must name a fixed S3 bucket')
        inp = _prefix(env.get('XYO_WEB_AOT_INPUT_PREFIX', 'web-aot/input/'))
        out = _prefix(env.get('XYO_WEB_AOT_OUTPUT_PREFIX', 'web-aot/output/'))
        if inp.startswith(out) or out.startswith(inp):
            raise ValueError('input and output prefixes must not overlap')
        # Validate exporter-only limits too, before any S3 call or subprocess.
        for name in LIMIT_ENV_NAMES:
            _optional_limit(env, name)
        return cls(bucket, inp, out,
                   _optional_limit(env, 'XYO_WEB_AOT_MAX_INPUT_BYTES'),
                   _optional_limit(env, 'XYO_WEB_AOT_MAX_OUTPUT_BYTES'),
                   _optional_limit(env, 'XYO_WEB_AOT_MAX_OUTPUT_FILES'),
                   _positive_int(env, 'XYO_WEB_AOT_BUILD_TIMEOUT', 240, 840))


def validate_event(event, settings):
    if not isinstance(event, dict) or set(event) != {'inputKey', 'jobId'}:
        raise ValueError('event must contain exactly inputKey and jobId')
    key, job = event['inputKey'], event['jobId']
    if not _key(key) or not key.startswith(settings.input_prefix) or not key.endswith('.sb3'):
        raise ValueError('inputKey must be an .sb3 key under the configured input prefix')
    if not isinstance(job, str) or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,63}', job):
        raise ValueError('jobId must be 1-64 ASCII letters, digits, underscore or hyphen')
    return key, job


def download(s3, settings, key, destination):
    response = s3.get_object(Bucket=settings.bucket, Key=key)
    body = response['Body']
    try:
        declared = response.get('ContentLength')
        if (type(declared) is not int or declared <= 0 or
                (settings.max_input and declared > settings.max_input)):
            raise BuildError('input size is outside the configured limit')
        count = 0
        with destination.open('xb') as stream:
            while True:
                # At most one byte beyond declared metadata, even without a
                # configured policy cap. Never materialize the whole object.
                chunk = body.read(min(1024 * 1024, declared - count + 1))
                if not chunk:
                    break
                count += len(chunk)
                if settings.max_input and count > settings.max_input:
                    raise BuildError('input exceeds the configured size limit')
                if count > declared:
                    raise BuildError('input size does not match S3 metadata')
                stream.write(chunk)
        if count != declared:
            raise BuildError('input size does not match S3 metadata')
    finally:
        body.close()


def compile_project(source, output, work, timeout):
    # Fixed image-owned command. Never execute event-supplied commands, flags or URLs.
    command = ['python3', '/opt/xyo/tools/web-aot/build.py',
               '--input', str(source), '--output', str(output),
               '--runtime', '/opt/xyo/runtime',
               '--timeout', str(max(1, int(timeout)))]
    # Do not pass Lambda's AWS credentials or runtime API to compiler subprocesses.
    env = {key: os.environ[key] for key in ('PATH', 'LD_LIBRARY_PATH', 'LANG', 'LC_ALL')
           if key in os.environ}
    for name in LIMIT_ENV_NAMES:
        if name in os.environ:
            # Only trusted deployment policy is forwarded, after validation.
            env[name] = str(_optional_limit(os.environ, name))
    env.update(HOME=str(work), TMPDIR=str(work))
    with subprocess.Popen(command, shell=False, cwd=work, env=env,
                          stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL, start_new_session=True) as process:
        try:
            code = process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            raise BuildError('compiler timed out') from None
        finally:
            # Kill descendants too, even if the exporter exited before its children.
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.wait()
        if code:
            raise BuildError('compiler failed')


def package(output, archive, settings):
    if not output.is_dir() or output.is_symlink():
        raise BuildError('compiler did not produce an output directory')
    files, total = [], 0
    for root, dirs, names in os.walk(output, followlinks=False):
        for name in dirs + names:
            path = Path(root) / name
            mode = path.lstat().st_mode
            if stat.S_ISLNK(mode) or not (stat.S_ISDIR(mode) or stat.S_ISREG(mode)):
                raise BuildError('compiler output contains a link or special file')
            if stat.S_ISREG(mode):
                total += path.stat().st_size
                files.append(path)
                if ((settings.max_files and len(files) > settings.max_files) or
                        (settings.max_output and total > settings.max_output)):
                    raise BuildError('compiler output exceeds the configured limit')
    if not files:
        raise BuildError('compiler produced no files')
    with zipfile.ZipFile(archive, 'x', compression=zipfile.ZIP_DEFLATED) as bundle:
        for path in sorted(files):
            bundle.write(path, path.relative_to(output).as_posix())
    if settings.max_output and archive.stat().st_size > settings.max_output:
        raise BuildError('output zip exceeds the configured limit')


def lambda_handler(event, context):
    settings = Settings.from_env(os.environ)
    key, job = validate_event(event, settings)
    timeout = settings.timeout
    if context is not None:
        # Reserve time for zip/upload and cleanup, never start a build at the deadline.
        timeout = min(timeout, context.get_remaining_time_in_millis() / 1000 - 30)
        if timeout <= 0:
            raise BuildError('insufficient invocation time remaining')
    import boto3  # Lambda supplies boto3; local unit tests require only the stdlib.
    from botocore.config import Config
    s3 = boto3.client('s3', config=Config(connect_timeout=5, read_timeout=20,
                                        retries={'max_attempts': 2}))
    output_key = f'{settings.output_prefix}{job}.zip'
    # The event is never used in a local path; warm invocations cannot share artifacts.
    with tempfile.TemporaryDirectory(prefix='xyo-web-aot-') as directory:
        work = Path(directory)
        source, output, archive = work / 'input.sb3', work / 'output', work / 'bundle.zip'
        download(s3, settings, key, source)
        compile_project(source, output, work, timeout)
        package(output, archive, settings)
        size = archive.stat().st_size
        s3.upload_file(str(archive), settings.bucket, output_key,
                       ExtraArgs={'ContentType': 'application/zip'})
    return {'jobId': job, 'bucket': settings.bucket, 'outputKey': output_key,
            'sizeBytes': size}
