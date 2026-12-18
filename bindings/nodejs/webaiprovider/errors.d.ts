export interface ErrorOptions {
  status?: number;
  code?: string;
  provider?: string | null;
  httpStatus?: number;
  retryAfterMs?: number | null;
  messageSubmitted?: boolean | null;
  capability?: number;
  fatal?: boolean;
}

export class WebAIProviderError extends Error {
  constructor(message?: string, options?: ErrorOptions);
  readonly status: number;
  readonly code: string;
  readonly provider: string | null;
  readonly httpStatus: number;
  readonly retryAfterMs: number | null;
  readonly messageSubmitted: boolean | null;
  readonly capability: number;
  readonly fatal: boolean;
}

export class RequestNotSentError extends WebAIProviderError {}
export class StreamError extends WebAIProviderError {}
export class FrameDecodeError extends StreamError {}
export class AuthenticationError extends WebAIProviderError {}
export class AccountPaused extends AuthenticationError {}
export class FeatureUnavailable extends WebAIProviderError {}
export class RateLimited extends WebAIProviderError {
  readonly retryAfter: number | null;
}
export class ChatRateLimit extends WebAIProviderError {}
export class PromptTooLong extends WebAIProviderError {}
export class CompatibilityError extends WebAIProviderError {}
export class RemoteNotFound extends WebAIProviderError {}
export class AmbiguousMatchError extends WebAIProviderError {}
export class UnsupportedOperationError extends WebAIProviderError {}
export class OperationCancelledError extends WebAIProviderError {}
export class TimeoutError extends WebAIProviderError {}
export class ConfigurationError extends WebAIProviderError {}
export class ContentError extends WebAIProviderError {}
export class AudioValidationError extends ContentError {}
export class TranscriptionError extends WebAIProviderError {}
export class ProfileError extends WebAIProviderError {}
export class ProfileNotFoundError extends ProfileError {}
export class ProfileSessionNotFoundError extends ProfileError {}
export class ProfileDependencyError extends ProfileError {}
export class ProfilePermissionError extends ProfileError {}
export class ProfileDatabaseError extends ProfileError {}
export class ProfileKeyringError extends ProfileError {}
export class ProfileDecryptionError extends ProfileError {}
export class ProfileTimeoutError extends ProfileError {}
export class ProfileInvalidResultError extends ProfileError {}

export function translateNativeError(error: unknown): unknown;
