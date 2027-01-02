use std::ffi::{c_char, CStr};
use std::fmt;
use std::mem::MaybeUninit;
use std::ptr::null;
use std::slice;
use std::time::Duration;

use crate::sys;

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum ErrorKind {
    InvalidArg,
    OutOfMemory,
    BufferTooSmall,
    AbiMismatch,
    InvalidState,
    Configuration,
    Cancelled,
    UnsupportedOperation,
    AmbiguousMatch,
    Timeout,
    Provider,
    RequestNotSent,
    Stream,
    FrameDecode,
    RemoteNotFound,
    Compatibility,
    Authentication,
    AccountPaused,
    FeatureUnavailable,
    RateLimited,
    ChatRateLimit,
    PromptTooLong,
    Content,
    AudioValidation,
    Transcription,
    Profile,
    ProfileNotFound,
    ProfileSessionNotFound,
    ProfileDependency,
    ProfilePermission,
    ProfileDatabase,
    ProfileKeyring,
    ProfileDecryption,
    ProfileTimeout,
    ProfileInvalidResult,
    Unknown(i32),
}

impl ErrorKind {
    pub fn from_status(status: sys::wp_status_t) -> Self {
        match status {
            sys::WP_ERR_INVALID_ARG => Self::InvalidArg,
            sys::WP_ERR_OUT_OF_MEMORY => Self::OutOfMemory,
            sys::WP_ERR_BUFFER_TOO_SMALL => Self::BufferTooSmall,
            sys::WP_ERR_ABI_MISMATCH => Self::AbiMismatch,
            sys::WP_ERR_INVALID_STATE => Self::InvalidState,
            sys::WP_ERR_CONFIGURATION => Self::Configuration,
            sys::WP_ERR_CANCELLED => Self::Cancelled,
            sys::WP_ERR_UNSUPPORTED_OPERATION => Self::UnsupportedOperation,
            sys::WP_ERR_AMBIGUOUS_MATCH => Self::AmbiguousMatch,
            sys::WP_ERR_TIMEOUT => Self::Timeout,
            sys::WP_ERR_PROVIDER => Self::Provider,
            sys::WP_ERR_REQUEST_NOT_SENT => Self::RequestNotSent,
            sys::WP_ERR_STREAM => Self::Stream,
            sys::WP_ERR_FRAME_DECODE => Self::FrameDecode,
            sys::WP_ERR_REMOTE_NOT_FOUND => Self::RemoteNotFound,
            sys::WP_ERR_COMPATIBILITY => Self::Compatibility,
            sys::WP_ERR_AUTH => Self::Authentication,
            sys::WP_ERR_ACCOUNT_PAUSED => Self::AccountPaused,
            sys::WP_ERR_FEATURE_UNAVAILABLE => Self::FeatureUnavailable,
            sys::WP_ERR_RATE_LIMITED => Self::RateLimited,
            sys::WP_ERR_CHAT_RATE_LIMIT => Self::ChatRateLimit,
            sys::WP_ERR_PROMPT_TOO_LONG => Self::PromptTooLong,
            sys::WP_ERR_CONTENT => Self::Content,
            sys::WP_ERR_AUDIO_VALIDATION => Self::AudioValidation,
            sys::WP_ERR_TRANSCRIPTION => Self::Transcription,
            sys::WP_ERR_PROFILE => Self::Profile,
            sys::WP_ERR_PROFILE_NOT_FOUND => Self::ProfileNotFound,
            sys::WP_ERR_PROFILE_SESSION_NOT_FOUND => Self::ProfileSessionNotFound,
            sys::WP_ERR_PROFILE_DEPENDENCY => Self::ProfileDependency,
            sys::WP_ERR_PROFILE_PERMISSION => Self::ProfilePermission,
            sys::WP_ERR_PROFILE_DATABASE => Self::ProfileDatabase,
            sys::WP_ERR_PROFILE_KEYRING => Self::ProfileKeyring,
            sys::WP_ERR_PROFILE_DECRYPTION => Self::ProfileDecryption,
            sys::WP_ERR_PROFILE_TIMEOUT => Self::ProfileTimeout,
            sys::WP_ERR_PROFILE_INVALID_RESULT => Self::ProfileInvalidResult,
            other => Self::Unknown(other),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WebAIError {
    pub status: i32,
    pub kind: ErrorKind,
    pub code: String,
    pub provider: String,
    pub http_status: u32,
    pub retry_after_ms: Option<i64>,
    pub message_submitted: Option<bool>,
    pub capability: u32,
    pub fatal: bool,
    pub message: String,
}

impl WebAIError {
    pub fn retry_after(&self) -> Option<Duration> {
        self.retry_after_ms
            .filter(|&ms| ms >= 0)
            .map(|ms| Duration::from_millis(ms as u64))
    }
}

impl fmt::Display for WebAIError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "[{}] {}", self.code, self.message)
    }
}

impl std::error::Error for WebAIError {}

pub type Result<T> = std::result::Result<T, WebAIError>;

pub struct ErrorGuard(sys::wp_error_t);

impl ErrorGuard {
    pub fn new() -> Self {
        crate::require_core_abi();
        let mut raw = MaybeUninit::<sys::wp_error_t>::zeroed();
        unsafe {
            sys::wp_error_init(raw.as_mut_ptr());
            Self(raw.assume_init())
        }
    }

    pub fn as_mut_ptr(&mut self) -> *mut sys::wp_error_t {
        &mut self.0
    }

    pub fn into_error(&self, fallback_status: sys::wp_status_t) -> WebAIError {
        let status = if self.0.status != sys::WP_OK {
            self.0.status
        } else {
            fallback_status
        };
        let code = unsafe { CStr::from_ptr(self.0.code.as_ptr()) }
            .to_string_lossy()
            .into_owned();
        let provider = if self.0.provider[0] != 0 {
            unsafe { CStr::from_ptr(self.0.provider.as_ptr()) }
                .to_string_lossy()
                .into_owned()
        } else {
            String::new()
        };
        let message = if !self.0.message.is_null() && self.0.message_len > 0 {
            let bytes =
                unsafe { slice::from_raw_parts(self.0.message as *const u8, self.0.message_len) };
            String::from_utf8_lossy(bytes).into_owned()
        } else {
            unsafe { CStr::from_ptr(sys::wp_status_code_name(status)) }
                .to_string_lossy()
                .into_owned()
        };
        let submitted = match self.0.message_submitted {
            sys::WP_TRISTATE_TRUE => Some(true),
            sys::WP_TRISTATE_FALSE => Some(false),
            _ => None,
        };
        WebAIError {
            status,
            kind: ErrorKind::from_status(status),
            code: if code.is_empty() {
                unsafe { CStr::from_ptr(sys::wp_status_code_name(status)) }
                    .to_string_lossy()
                    .into_owned()
            } else {
                code
            },
            provider,
            http_status: self.0.http_status,
            retry_after_ms: (self.0.retry_after_ms >= 0).then_some(self.0.retry_after_ms),
            message_submitted: submitted,
            capability: self.0.capability,
            fatal: self.0.fatal != 0,
            message,
        }
    }
}

impl Default for ErrorGuard {
    fn default() -> Self {
        Self::new()
    }
}

impl Drop for ErrorGuard {
    fn drop(&mut self) {
        unsafe { sys::wp_error_reset(&mut self.0) };
    }
}

#[inline]
pub fn str_view(s: &str) -> sys::wp_str_view_t {
    sys::wp_str_view_t {
        data: if s.is_empty() {
            null()
        } else {
            s.as_ptr() as *const c_char
        },
        len: s.len(),
    }
}

#[inline]
pub fn bytes_view(b: &[u8]) -> sys::wp_bytes_view_t {
    sys::wp_bytes_view_t {
        data: if b.is_empty() { null() } else { b.as_ptr() },
        len: b.len(),
    }
}

pub fn view_to_string(v: sys::wp_str_view_t) -> String {
    if v.data.is_null() || v.len == 0 {
        String::new()
    } else {
        let bytes = unsafe { slice::from_raw_parts(v.data as *const u8, v.len) };
        String::from_utf8_lossy(bytes).into_owned()
    }
}

pub(crate) fn from_raw_error(status: sys::wp_status_t, err: *const sys::wp_error_t) -> WebAIError {
    if err.is_null() {
        let code = unsafe { CStr::from_ptr(sys::wp_status_code_name(status)) }
            .to_string_lossy()
            .into_owned();
        return WebAIError {
            status,
            kind: ErrorKind::from_status(status),
            message: code.clone(),
            code,
            provider: String::new(),
            http_status: 0,
            retry_after_ms: None,
            message_submitted: None,
            capability: 0,
            fatal: true,
        };
    }
    let e = unsafe { &*err };
    let effective_status = if e.status != sys::WP_OK {
        e.status
    } else {
        status
    };
    let code = unsafe { CStr::from_ptr(e.code.as_ptr()) }
        .to_string_lossy()
        .into_owned();
    let provider = if e.provider[0] != 0 {
        unsafe { CStr::from_ptr(e.provider.as_ptr()) }
            .to_string_lossy()
            .into_owned()
    } else {
        String::new()
    };
    let message = if !e.message.is_null() && e.message_len > 0 {
        let bytes = unsafe { slice::from_raw_parts(e.message as *const u8, e.message_len) };
        String::from_utf8_lossy(bytes).into_owned()
    } else {
        unsafe { CStr::from_ptr(sys::wp_status_code_name(effective_status)) }
            .to_string_lossy()
            .into_owned()
    };
    let submitted = match e.message_submitted {
        sys::WP_TRISTATE_TRUE => Some(true),
        sys::WP_TRISTATE_FALSE => Some(false),
        _ => None,
    };
    WebAIError {
        status: effective_status,
        kind: ErrorKind::from_status(effective_status),
        code: if code.is_empty() {
            unsafe { CStr::from_ptr(sys::wp_status_code_name(effective_status)) }
                .to_string_lossy()
                .into_owned()
        } else {
            code
        },
        provider,
        http_status: e.http_status,
        retry_after_ms: (e.retry_after_ms >= 0).then_some(e.retry_after_ms),
        message_submitted: submitted,
        capability: e.capability,
        fatal: e.fatal != 0,
        message,
    }
}

pub fn owned_str_to_string(mut owned: sys::wp_owned_str_t) -> String {
    let out = if owned.data.is_null() || owned.len == 0 {
        String::new()
    } else {
        let bytes = unsafe { slice::from_raw_parts(owned.data as *const u8, owned.len) };
        String::from_utf8_lossy(bytes).into_owned()
    };
    unsafe { sys::wp_owned_str_free(&mut owned) };
    out
}
