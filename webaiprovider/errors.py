from __future__ import annotations

import math
from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    from .base import Capability


class WebAIProviderError(RuntimeError):
    code = "provider_error"
    message_submitted: bool | None = None


class RequestNotSentError(WebAIProviderError):
    code = "request_not_sent"
    message_submitted = False


class StreamError(WebAIProviderError):
    code = "stream_error"


class FrameDecodeError(StreamError):
    code = "frame_decode_error"


class AuthenticationError(WebAIProviderError):
    code = "authentication_error"


class AccountPaused(AuthenticationError):
    code = "account_paused"


class FeatureUnavailable(WebAIProviderError):
    code = "feature_unavailable"

    def __init__(self, capability: Capability, reason: str = "unsupported"):
        super().__init__(f"{capability.value}: {reason}")
        self.capability = capability
        self.reason = reason


class RateLimited(WebAIProviderError):
    code = "rate_limited"

    def __init__(
        self,
        retry_after: float | None = None,
        *,
        message_submitted: bool | None = None,
        provider: str | None = None,
    ):
        subject = provider.strip() if isinstance(provider, str) and provider.strip() else "Provider"
        if (
            isinstance(retry_after, (int, float))
            and not isinstance(retry_after, bool)
            and math.isfinite(retry_after)
            and retry_after > 0
        ):
            message = f"{subject} rate limit reached. Retry after {retry_after:g} seconds."
        else:
            message = f"{subject} rate limit reached. Please try again later."
        super().__init__(message)
        self.retry_after = retry_after
        self.message_submitted = message_submitted
        self.provider = provider


class ChatRateLimit(WebAIProviderError):
    code = "chat_rate_limit"

    def __init__(
        self,
        *,
        message_submitted: bool | None = None,
        provider: str | None = None,
    ):
        subject = provider.strip() if isinstance(provider, str) and provider.strip() else "Provider"
        super().__init__(f"{subject} chat limit reached. Start a new chat to continue.")
        self.message_submitted = message_submitted
        self.provider = provider


_CHAT_LIMIT_CODES = (
    "conversation_limit",
    "conversation_length_limit",
    "context_length_exceeded",
    "chat_limit_exceeded",
)
_CHAT_LIMIT_PHRASES = (
    "length limit for this chat",
    "maximum length for this conversation",
    "exceed the length limit",
    "conversation is too long",
    "context length exceeded",
    "reached the maximum length",
)
_RATE_LIMIT_CODES = (
    "rate_limit",
    "model_rate_limit",
    "too_many_requests",
    "quota",
    "overloaded",
    "message_cap",
)
_RATE_LIMIT_PHRASES = (
    "rate limit",
    "too many requests",
    "usage limit",
    "usage cap",
    "message cap",
    "quota exceeded",
)


def classify_limit_error(
    error: Any,
    *,
    provider: str | None = None,
    message_submitted: bool | None = None,
) -> RateLimited | ChatRateLimit | None:
    """Classify a provider error payload into `ChatRateLimit` or `RateLimited` when certain."""
    if error is None:
        return None
    if isinstance(error, dict) and isinstance(error.get("error"), (dict, str)):
        inner = classify_limit_error(
            error["error"], provider=provider, message_submitted=message_submitted
        )
        if inner is not None:
            return inner

    if isinstance(error, dict):
        code = str(error.get("code") or error.get("type") or "").strip().lower()
        detail = error.get("detail")
        if isinstance(detail, dict):
            nested = classify_limit_error(
                detail, provider=provider, message_submitted=message_submitted
            )
            if nested is not None:
                return nested
            detail_text = str(detail.get("message") or detail.get("code") or "")
        else:
            detail_text = str(detail or "")
        msg = " ".join(
            part for part in (str(error.get("message") or ""), detail_text) if part
        ).lower()
        retry_raw = error.get("retry_after")
        if retry_raw is None:
            retry_raw = error.get("retryAfter")
    else:
        code = ""
        msg = str(error).lower()
        retry_raw = None

    if any(token in code for token in _CHAT_LIMIT_CODES) or any(
        phrase in msg for phrase in _CHAT_LIMIT_PHRASES
    ):
        return ChatRateLimit(message_submitted=message_submitted, provider=provider)

    if any(token in code for token in _RATE_LIMIT_CODES) or any(
        phrase in msg for phrase in _RATE_LIMIT_PHRASES
    ):
        delay: float | None = None
        if retry_raw is not None and not isinstance(retry_raw, bool):
            try:
                parsed = float(retry_raw)
                if math.isfinite(parsed) and parsed > 0:
                    delay = parsed
            except (TypeError, ValueError):
                delay = None
        return RateLimited(delay, message_submitted=message_submitted, provider=provider)

    return None


class CompatibilityError(WebAIProviderError):
    code = "compatibility_error"

    def __init__(self, message: str = "provider capability changed") -> None:
        super().__init__(message)


class RemoteNotFound(WebAIProviderError):
    code = "remote_not_found"


class ProfileError(WebAIProviderError):
    code = "profile_error"
    default_message = "Could not read the browser profile (unexpected error); check Python dependencies and profile access."

    def __init__(self, message: str | None = None):
        super().__init__(message or self.default_message)


class ProfileNotFoundError(ProfileError):
    code = "profile_not_found"
    default_message = "The default browser profile was not found"


class ProfileSessionNotFoundError(ProfileError):
    code = "profile_session_not_found"
    default_message = "No active provider session was found in this profile."


class ProfileDependencyError(ProfileError):
    code = "profile_dependency_missing"
    default_message = "Browser profile reader dependencies are missing; update dependencies in the application's Python environment."


class ProfilePermissionError(ProfileError):
    code = "profile_permission_denied"
    default_message = (
        "Access to the profile file was denied; run the application as the profile owner."
    )


class ProfileDatabaseError(ProfileError):
    code = "profile_database_error"
    default_message = "Could not read the cookie database; close the browser and try again."


class ProfileKeyringError(ProfileError):
    code = "profile_keyring_error"
    default_message = "Could not access the system keyring; check the desktop session and whether the keyring is unlocked."


class ProfileDecryptionError(ProfileError):
    code = "profile_decryption_error"
    default_message = "Could not decrypt browser cookies; keyring access or browser encryption may be incompatible."


class ProfileTimeoutError(ProfileError):
    code = "profile_timeout"
    default_message = "Timed out reading the profile; unlock the system keyring."


class ProfileInvalidResultError(ProfileError):
    code = "profile_invalid_result"
    default_message = "The profile reader returned an invalid result."


class AmbiguousMatchError(WebAIProviderError):
    code = "ambiguous_match"


class UnsupportedOperationError(WebAIProviderError):
    code = "unsupported_operation"


class OperationCancelledError(WebAIProviderError):
    code = "operation_cancelled"


class ConfigurationError(WebAIProviderError):
    code = "configuration_error"


class ContentError(WebAIProviderError):
    code = "content_error"
