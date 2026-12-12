from __future__ import annotations

import math
from typing import TYPE_CHECKING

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


class PromptTooLong(WebAIProviderError):
    code = "prompt_too_long"

    def __init__(
        self,
        *,
        message_submitted: bool | None = None,
        provider: str | None = None,
    ):
        subject = provider.strip() if isinstance(provider, str) and provider.strip() else "Provider"
        super().__init__(
            f"{subject} prompt exceeds the maximum allowed length. Shorten the prompt and try again."
        )
        self.message_submitted = message_submitted
        self.provider = provider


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


class AudioValidationError(ContentError):
    """Raised when input audio is empty, corrupt, unsupported, or exceeds limits."""

    code = "audio_validation_error"


class TranscriptionError(WebAIProviderError):
    """Raised when a provider speech-to-text stream or request fails."""

    code = "transcription_error"

    def __init__(
        self,
        message: str = "Audio transcription failed",
        *,
        provider: str | None = None,
        code: str | None = None,
        fatal: bool = True,
    ) -> None:
        super().__init__(message)
        self.provider = provider
        if code is not None:
            self.code = code
        self.remote_code = code
        self.fatal = fatal
