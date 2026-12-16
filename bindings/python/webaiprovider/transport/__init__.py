"""Public transport protocol interfaces and native retry-header parser."""

from __future__ import annotations

from .._native_bridge import _core
from .base import (
    AsyncStreamResponse,
    AsyncTransport,
    StreamResponse,
    Transport,
    TransportConfig,
    TransportResponse,
)


def parse_retry_after(value: str | None) -> float | None:
    """Parse an HTTP Retry-After header via the native C core."""
    if not value or _core is None:
        return None
    ms = _core.parse_retry_after_ms(str(value))
    return (ms / 1000.0) if ms is not None else None


__all__ = [
    "AsyncTransport",
    "Transport",
    "TransportConfig",
    "TransportResponse",
    "StreamResponse",
    "AsyncStreamResponse",
    "parse_retry_after",
]
