"use strict";

class WebAIProviderError extends Error {
  constructor(message, opts = {}) {
    super(message || "Provider error");
    this.name = this.constructor.name;
    this.status = opts.status ?? 100;
    this.code = opts.code ?? "provider_error";
    this.provider = opts.provider ?? null;
    this.httpStatus = opts.httpStatus ?? 0;
    this.retryAfterMs = opts.retryAfterMs ?? null;
    this.messageSubmitted = opts.messageSubmitted ?? null;
    this.capability = opts.capability ?? 0;
    this.fatal = opts.fatal ?? true;
  }
}

class RequestNotSentError extends WebAIProviderError {}
class StreamError extends WebAIProviderError {}
class FrameDecodeError extends StreamError {}
class AuthenticationError extends WebAIProviderError {}
class AccountPaused extends AuthenticationError {}
class FeatureUnavailable extends WebAIProviderError {}

class RateLimited extends WebAIProviderError {
  constructor(message, opts = {}) {
    super(message, opts);
    this.retryAfter =
      typeof opts.retryAfterMs === "number" && opts.retryAfterMs >= 0
        ? opts.retryAfterMs / 1000
        : null;
  }
}

class ChatRateLimit extends WebAIProviderError {}
class PromptTooLong extends WebAIProviderError {}
class CompatibilityError extends WebAIProviderError {}
class RemoteNotFound extends WebAIProviderError {}
class AmbiguousMatchError extends WebAIProviderError {}
class UnsupportedOperationError extends WebAIProviderError {}
class OperationCancelledError extends WebAIProviderError {}
class TimeoutError extends WebAIProviderError {}
class ConfigurationError extends WebAIProviderError {}
class ContentError extends WebAIProviderError {}
class AudioValidationError extends ContentError {}
class TranscriptionError extends WebAIProviderError {}

class ProfileError extends WebAIProviderError {}
class ProfileNotFoundError extends ProfileError {}
class ProfileSessionNotFoundError extends ProfileError {}
class ProfileDependencyError extends ProfileError {}
class ProfilePermissionError extends ProfileError {}
class ProfileDatabaseError extends ProfileError {}
class ProfileKeyringError extends ProfileError {}
class ProfileDecryptionError extends ProfileError {}
class ProfileTimeoutError extends ProfileError {}
class ProfileInvalidResultError extends ProfileError {}

const STATUS_CLASS_MAP = {
  6: ConfigurationError,
  7: OperationCancelledError,
  8: UnsupportedOperationError,
  9: AmbiguousMatchError,
  10: TimeoutError,
  101: RequestNotSentError,
  102: StreamError,
  103: FrameDecodeError,
  104: RemoteNotFound,
  105: CompatibilityError,
  200: AuthenticationError,
  201: AccountPaused,
  202: FeatureUnavailable,
  203: RateLimited,
  204: ChatRateLimit,
  205: PromptTooLong,
  300: ContentError,
  301: AudioValidationError,
  302: TranscriptionError,
  400: ProfileError,
  401: ProfileNotFoundError,
  402: ProfileSessionNotFoundError,
  403: ProfileDependencyError,
  404: ProfilePermissionError,
  405: ProfileDatabaseError,
  406: ProfileKeyringError,
  407: ProfileDecryptionError,
  408: ProfileTimeoutError,
  409: ProfileInvalidResultError,
};

function translateNativeError(err) {
  if (!err || typeof err !== "object" || typeof err.wpStatus !== "number") {
    return err;
  }
  const Cls = STATUS_CLASS_MAP[err.wpStatus] || WebAIProviderError;
  return new Cls(err.message, {
    status: err.wpStatus,
    code: err.wpCode || "provider_error",
    provider: err.wpProvider || null,
    httpStatus: err.wpHttpStatus || 0,
    retryAfterMs: typeof err.wpRetryAfterMs === "number" && err.wpRetryAfterMs >= 0 ? err.wpRetryAfterMs : null,
    messageSubmitted: err.wpMessageSubmitted ?? null,
    capability: err.wpCapability || 0,
    fatal: err.wpFatal ?? true,
  });
}

module.exports = {
  WebAIProviderError,
  RequestNotSentError,
  StreamError,
  FrameDecodeError,
  AuthenticationError,
  AccountPaused,
  FeatureUnavailable,
  RateLimited,
  ChatRateLimit,
  PromptTooLong,
  CompatibilityError,
  RemoteNotFound,
  AmbiguousMatchError,
  UnsupportedOperationError,
  OperationCancelledError,
  TimeoutError,
  ConfigurationError,
  ContentError,
  AudioValidationError,
  TranscriptionError,
  ProfileError,
  ProfileNotFoundError,
  ProfileSessionNotFoundError,
  ProfileDependencyError,
  ProfilePermissionError,
  ProfileDatabaseError,
  ProfileKeyringError,
  ProfileDecryptionError,
  ProfileTimeoutError,
  ProfileInvalidResultError,
  translateNativeError,
};
