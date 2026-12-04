"""Validation for complete Git object IDs."""
from __future__ import annotations

import re


_FULL_OBJECT_ID = re.compile(r"(?:[0-9a-f]{64}|[0-9a-f]{40})")


def is_full_object_id(value: object) -> bool:
    """Return whether value is exactly a lowercase SHA-1 or SHA-256 object ID."""
    return isinstance(value, str) and _FULL_OBJECT_ID.fullmatch(value) is not None
