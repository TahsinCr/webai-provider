"""Thin adapter between optional C99 CPython ``_core`` and pure-Python APIs."""

from __future__ import annotations

import threading
from collections.abc import Mapping
from typing import Any

from .base import Capability
from .errors import (
    AccountPaused,
    AmbiguousMatchError,
    AudioValidationError,
    AuthenticationError,
    ChatRateLimit,
    CompatibilityError,
    ConfigurationError,
    FeatureUnavailable,
    FrameDecodeError,
    OperationCancelledError,
    PromptTooLong,
    RateLimited,
    RemoteNotFound,
    RequestNotSentError,
    StreamError,
    TranscriptionError,
    UnsupportedOperationError,
    WebAIProviderError,
)

try:
    from . import _core
except ImportError:  # pragma: no cover - optional compiled extension fallback
    _core = None  # type: ignore[assignment]

_RUNTIME_LOCK = threading.Lock()
_DEFAULT_RUNTIME: Any = None


def has_native_core() -> bool:
    """Return True when the compiled C99 ``webaiprovider._core`` extension is loaded."""
    return _core is not None


def default_runtime() -> Any:
    """Return the process-wide lazily constructed native Runtime handle."""
    if _core is None:
        return None
    global _DEFAULT_RUNTIME
    with _RUNTIME_LOCK:
        if _DEFAULT_RUNTIME is None:
            _DEFAULT_RUNTIME = _core.Runtime()
        return _DEFAULT_RUNTIME


def _capability_from_code(raw_cap: int) -> Capability:
    for cap in Capability:
        if raw_cap != 0 and cap.name:
            continue
    mapping = {
        1: Capability.CHAT,
        14: Capability.MODELS,
        18: Capability.CHAT_BRANCH,
        21: Capability.DEEP_RESEARCH,
    }
    return mapping.get(raw_cap, Capability.CHAT)


def translate_core_error(exc: Exception) -> WebAIProviderError:
    """Map a ``_core.CoreError`` instance onto the public Python error taxonomy."""
    if _core is None or not isinstance(exc, _core.CoreError):
        return WebAIProviderError(str(exc))

    status = int(getattr(exc, "status", _core.WP_ERR_PROVIDER))
    msg = str(getattr(exc, "message", None) or exc)
    provider_raw = getattr(exc, "provider", "") or None
    submitted = getattr(exc, "message_submitted", None)
    retry_ms = int(getattr(exc, "retry_after_ms", -1))
    retry_after = (retry_ms / 1000.0) if retry_ms >= 0 else None

    if status == _core.WP_ERR_FRAME_DECODE:
        return FrameDecodeError(msg)
    if status == _core.WP_ERR_RATE_LIMITED:
        return RateLimited(
            retry_after=retry_after,
            message_submitted=submitted,
            provider=provider_raw,
        )
    if status == _core.WP_ERR_CHAT_RATE_LIMIT:
        return ChatRateLimit(message_submitted=submitted, provider=provider_raw)
    if status == _core.WP_ERR_PROMPT_TOO_LONG:
        return PromptTooLong(message_submitted=submitted, provider=provider_raw)
    if status == _core.WP_ERR_ACCOUNT_PAUSED:
        return AccountPaused(msg)
    if status == _core.WP_ERR_AUTH:
        return AuthenticationError(msg)
    if status == _core.WP_ERR_FEATURE_UNAVAILABLE:
        cap = _capability_from_code(int(getattr(exc, "capability", 0)))
        return FeatureUnavailable(cap, reason=msg)
    if status == _core.WP_ERR_REMOTE_NOT_FOUND:
        return RemoteNotFound(msg)
    if status == _core.WP_ERR_CANCELLED:
        return OperationCancelledError(msg)
    if status == _core.WP_ERR_UNSUPPORTED_OPERATION:
        return UnsupportedOperationError(msg)
    if status == _core.WP_ERR_CONFIGURATION:
        return ConfigurationError(msg)
    if status == _core.WP_ERR_AMBIGUOUS_MATCH:
        return AmbiguousMatchError(msg)
    if status == _core.WP_ERR_COMPATIBILITY:
        return CompatibilityError(msg)
    if status == _core.WP_ERR_STREAM:
        return StreamError(msg)
    if status == _core.WP_ERR_REQUEST_NOT_SENT:
        return RequestNotSentError(msg)
    if status == _core.WP_ERR_AUDIO_VALIDATION:
        return AudioValidationError(msg)
    if status == _core.WP_ERR_TRANSCRIPTION:
        return TranscriptionError(
            msg,
            provider=provider_raw,
            code=getattr(exc, "code", None),
            fatal=bool(getattr(exc, "fatal", True)),
        )
    return WebAIProviderError(msg)


def native_lz4_decompress(
    payload: bytes,
    max_output_bytes: int = 64 * 1024 * 1024,
) -> bytes | None:
    """Decompress a 4-byte-LE length-prefixed LZ4 block via native C core when available."""
    if _core is None:
        return None
    try:
        return bytes(_core.lz4_decompress(payload, max_output_bytes))
    except _core.CoreError:
        return None


def native_session_fingerprint(provider_name: str, cookie_map: Mapping[str, str]) -> str | None:
    """Compute a validated SHA-256 session fingerprint via native C core when available."""
    if _core is None or not cookie_map:
        return None
    if _core.parse_provider(provider_name) == _core.WP_PROVIDER_UNKNOWN:
        return None
    plain = {str(k): str(v) for k, v in cookie_map.items() if v}
    if not plain or not _core.cookie_policy_validate(provider_name, plain):
        return None
    rt = default_runtime()
    if rt is None:
        return None
    try:
        acc = _core.Account(rt, provider_name, plain)
        return str(acc.session_fingerprint())
    except _core.CoreError:
        return None
