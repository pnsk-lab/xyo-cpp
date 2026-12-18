"""Optional Web AOT deployment limits. Zero means no application policy cap.

These settings do not remove Wasm's 2 GiB memory ceiling, Lambda's time/disk
limits, or the memory required to parse/build a project. Configure positive
caps when operating a service with untrusted uploads.
"""
from dataclasses import dataclass, fields
import os
from typing import Mapping


# Shared contract with deploy/web-aot/handler.py's isolated import-safe allowlist.
_ENV_FIELDS = {
    'XYO_WEB_AOT_MAX_INPUT_BYTES': 'max_input_bytes',
    'XYO_WEB_AOT_MAX_OUTPUT_BYTES': 'max_output_bytes',
    'XYO_WEB_AOT_MAX_OUTPUT_FILES': 'max_output_files',
    'XYO_WEB_AOT_MAX_EXPANDED_BYTES': 'max_expanded_bytes',
    'XYO_WEB_AOT_MAX_ZIP_ENTRIES': 'max_zip_entries',
    'XYO_WEB_AOT_MAX_PROJECT_JSON_BYTES': 'max_project_json_bytes',
    'XYO_WEB_AOT_MAX_TARGETS': 'max_targets',
    'XYO_WEB_AOT_MAX_BUNDLE_BYTES': 'max_bundle_bytes',
}
LIMIT_ENV_NAMES = tuple(_ENV_FIELDS)


def read_limit(env: Mapping[str, str], name: str, default: int = 0) -> int:
    """Read a nonnegative ASCII decimal policy; reject signs/floats/booleans."""
    if type(default) is not int or default < 0:
        raise ValueError('limit default must be a nonnegative integer')
    text = env.get(name, str(default))
    if not isinstance(text, str) or not text.isascii() or not text.isdecimal():
        raise ValueError(f'invalid {name}: expected a nonnegative ASCII integer')
    return int(text)


def exceeds(value: int, limit: int) -> bool:
    """Whether a nonnegative measured size/count exceeds an optional cap."""
    if type(value) is not int or value < 0 or type(limit) is not int or limit < 0:
        raise ValueError('size/count and limit must be nonnegative integers')
    return limit != 0 and value > limit


def require_within(value: int, limit: int, label: str = 'value') -> int:
    """Return the measured value or reject it if a positive policy cap applies."""
    if exceeds(value, limit):
        raise ValueError(f'{label} exceeds the configured limit ({value} > {limit})')
    return value


@dataclass(frozen=True)
class Limits:
    max_input_bytes: int = 0
    max_output_bytes: int = 0
    max_output_files: int = 0
    max_expanded_bytes: int = 0
    max_zip_entries: int = 0
    max_project_json_bytes: int = 0
    max_targets: int = 0
    max_bundle_bytes: int = 0

    def __post_init__(self):
        for field in fields(self):
            value = getattr(self, field.name)
            if type(value) is not int or value < 0:
                raise ValueError(f'{field.name} must be a nonnegative integer')

    @classmethod
    def from_env(cls, env: Mapping[str, str] | None = None):
        env = os.environ if env is None else env
        return cls(**{field: read_limit(env, name) for name, field in _ENV_FIELDS.items()})

    def to_env(self) -> dict[str, str]:
        """Canonical trusted child-process environment without unrelated flags."""
        return {name: str(getattr(self, field)) for name, field in _ENV_FIELDS.items()}
