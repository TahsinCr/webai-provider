pub mod async_client;
mod client;
pub mod error;
pub mod events;
mod lifecycle;
mod markdown;
pub mod models;
mod operation;
pub mod providers;
pub mod reactor;
mod resources;
pub use lifecycle::{Artifact, FileReference, Source};
pub use operation::{
    AsyncMessageOperation, MessageEvents, MessageOperation, OperationContext, OperationHook,
    SdkEvent, SdkEvents, Subscription,
};
pub use resources::{AsyncProjectHandle, MatchMode, Message, ProjectHandle, Responses};
pub mod store;
pub mod stream;
pub mod sys;

#[cfg(test)]
mod parity_tests;

use std::ffi::{c_char, CStr};
use std::fmt;
use std::mem::MaybeUninit;
use std::ptr::null;
use std::slice;
use std::str::FromStr;

pub use async_client::{
    spawn_c_task, AsyncAudioStream, AsyncAudioView, AsyncChatHandle, AsyncChatSendBuilder,
    AsyncChatSendOptions, AsyncChatsView, AsyncClient, AsyncModelsView, AsyncProjectsView,
    AsyncResearchView, ChatStream,
};
pub use client::{
    Account, AccountOptions, AudioStream, AudioView, CancelToken, ChatHandle, ChatSendBuilder,
    ChatSendOptions, ChatsView, Client, ClientOptions, ModelsView, ProjectsView, ResearchView,
    Runtime, SentinelRuntime,
};
pub use error::{ErrorKind, Result, WebAIError};
pub use events::{ErrorPolicy, EventBus, EventEnvelope, EventFilter, Subscription as EventSubscription};
pub use providers::chatgpt::ChatGPTModels;
pub use providers::claude::ClaudeModels;
pub use providers::gemini::GeminiModels;
pub use providers::grok::GrokModels;
pub use providers::{
    ChatGPT, Claude, EffortRef, Gemini, Generic, Grok, ModelRef, ModelSelection, Models,
    ProviderSpec,
};
pub use reactor::{Reactor, ReactorFuture};
pub use models::{
    AccountInfo, AttachmentInfo, AttachmentInput, AudioConfig, AudioFormat, AudioLimits, ChatPage,
    ChatSummary, DownloadedResource, MessageAction, ModelCatalog, ModelInfo, ProjectInfo,
    ProjectOptions, ProjectPage, ResearchSession, Response, ResponsePart, TranscriptionEvent,
    TranscriptionEventKind, TranscriptionResult,
};
pub use store::{CredentialStore, FileCredentialStore, MemoryCredentialStore, StoredAccount};
pub use stream::{
    JspbDecoder, OperationState, ResearchStatus, SseDecoder, SseFrame, StreamEvent,
    StreamEventKind, TimingSnapshot, ToolKind,
};

#[derive(Debug, Copy, Clone, PartialEq, Eq, Hash)]
pub enum ProviderType {
    ChatGPT,
    Claude,
    Gemini,
    Grok,
}

impl ProviderType {
    pub fn to_raw(self) -> sys::wp_provider_type_t {
        match self {
            Self::ChatGPT => sys::WP_PROVIDER_CHATGPT,
            Self::Claude => sys::WP_PROVIDER_CLAUDE,
            Self::Gemini => sys::WP_PROVIDER_GEMINI,
            Self::Grok => sys::WP_PROVIDER_GROK,
        }
    }

    pub fn from_raw(raw: sys::wp_provider_type_t) -> Option<Self> {
        match raw {
            sys::WP_PROVIDER_CHATGPT => Some(Self::ChatGPT),
            sys::WP_PROVIDER_CLAUDE => Some(Self::Claude),
            sys::WP_PROVIDER_GEMINI => Some(Self::Gemini),
            sys::WP_PROVIDER_GROK => Some(Self::Grok),
            _ => None,
        }
    }

    pub fn as_str(self) -> &'static str {
        unsafe { CStr::from_ptr(sys::wp_provider_type_name(self.to_raw())) }
            .to_str()
            .unwrap_or("unknown")
    }
}

impl FromStr for ProviderType {
    type Err = WebAIError;

    fn from_str(s: &str) -> Result<Self> {
        let parsed = unsafe { sys::wp_provider_type_parse(error::str_view(s)) };
        Self::from_raw(parsed).ok_or_else(|| WebAIError {
            status: sys::WP_ERR_INVALID_ARG,
            kind: ErrorKind::InvalidArg,
            code: "invalid_arg".to_string(),
            provider: String::new(),
            http_status: 0,
            retry_after_ms: None,
            message_submitted: None,
            capability: 0,
            fatal: true,
            message: format!("Unknown provider type: {s}"),
        })
    }
}

impl fmt::Display for ProviderType {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.as_str())
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
#[repr(i32)]
pub enum Capability {
    Chat = sys::WP_CAP_CHAT,
    Temporary = sys::WP_CAP_TEMPORARY,
    History = sys::WP_CAP_HISTORY,
    Rename = sys::WP_CAP_RENAME,
    Delete = sys::WP_CAP_DELETE,
    Auth = sys::WP_CAP_AUTH,
    Attachments = sys::WP_CAP_ATTACHMENTS,
    Resources = sys::WP_CAP_RESOURCES,
    Projects = sys::WP_CAP_PROJECTS,
    ProjectCreate = sys::WP_CAP_PROJECT_CREATE,
    ProjectUpdate = sys::WP_CAP_PROJECT_UPDATE,
    ProjectDelete = sys::WP_CAP_PROJECT_DELETE,
    ProjectMembership = sys::WP_CAP_PROJECT_MEMBERSHIP,
    Models = sys::WP_CAP_MODELS,
    Effort = sys::WP_CAP_EFFORT,
    MessageEdit = sys::WP_CAP_MESSAGE_EDIT,
    MessageRetry = sys::WP_CAP_MESSAGE_RETRY,
    ChatBranch = sys::WP_CAP_CHAT_BRANCH,
    WebSearch = sys::WP_CAP_WEB_SEARCH,
    ImageGeneration = sys::WP_CAP_IMAGE_GENERATION,
    DeepResearch = sys::WP_CAP_DEEP_RESEARCH,
    Transcribe = sys::WP_CAP_TRANSCRIBE,
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum LifecycleState {
    Created,
    Opening,
    Open,
    OpenFailed,
    Closing,
    Closed,
    CloseFailed,
}

impl LifecycleState {
    pub(crate) fn from_raw(raw: sys::wp_lifecycle_state_t) -> Self {
        match raw {
            sys::WP_LIFECYCLE_CREATED => Self::Created,
            sys::WP_LIFECYCLE_OPENING => Self::Opening,
            sys::WP_LIFECYCLE_OPEN => Self::Open,
            sys::WP_LIFECYCLE_OPEN_FAILED => Self::OpenFailed,
            sys::WP_LIFECYCLE_CLOSING => Self::Closing,
            sys::WP_LIFECYCLE_CLOSED => Self::Closed,
            _ => Self::CloseFailed,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CookiePolicyInfo {
    pub provider: Option<ProviderType>,
    pub origin: String,
    pub host: String,
    pub browser_domain: String,
    pub required_cookie: String,
    pub allow_chunks: bool,
}

pub fn abi_version() -> u32 {
    unsafe { sys::wp_abi_version() }
}

pub fn version_string() -> &'static str {
    unsafe { CStr::from_ptr(sys::wp_version_string()) }
        .to_str()
        .unwrap_or("")
}

pub fn cookie_policy_info(provider: ProviderType) -> Result<CookiePolicyInfo> {
    let info = MaybeUninit::<sys::wp_cookie_policy_info_t>::zeroed();
    let mut i = unsafe { info.assume_init() };
    i.struct_size = std::mem::size_of::<sys::wp_cookie_policy_info_t>() as u32;
    let mut err = error::ErrorGuard::new();
    let rc = unsafe { sys::wp_cookie_policy_get(provider.to_raw(), &mut i, err.as_mut_ptr()) };
    if rc != sys::WP_OK {
        return Err(err.into_error(rc));
    }
    Ok(CookiePolicyInfo {
        provider: ProviderType::from_raw(i.provider),
        origin: error::view_to_string(i.origin),
        host: error::view_to_string(i.host),
        browser_domain: error::view_to_string(i.browser_domain),
        required_cookie: error::view_to_string(i.required_cookie),
        allow_chunks: i.allow_chunks != 0,
    })
}

pub fn cookie_policy_validate(provider: ProviderType, cookies: &[(&str, &str)]) -> Result<()> {
    let kvs: Vec<sys::wp_kv_t> = cookies
        .iter()
        .map(|(k, v)| sys::wp_kv_t {
            key: error::str_view(k),
            value: error::str_view(v),
        })
        .collect();
    let list = sys::wp_kv_list_t {
        items: if kvs.is_empty() { null() } else { kvs.as_ptr() },
        count: kvs.len(),
    };
    let mut err = error::ErrorGuard::new();
    let rc = unsafe { sys::wp_cookie_policy_validate(provider.to_raw(), list, err.as_mut_ptr()) };
    if rc != sys::WP_OK {
        return Err(err.into_error(rc));
    }
    Ok(())
}

pub fn sentinel_fnv1a_utf8(input: &str) -> Result<String> {
    let mut hex = [0 as c_char; 9];
    let mut err = error::ErrorGuard::new();
    let rc = unsafe {
        sys::wp_sentinel_fnv1a_utf8(error::str_view(input), hex.as_mut_ptr(), err.as_mut_ptr())
    };
    if rc != sys::WP_OK {
        return Err(err.into_error(rc));
    }
    Ok(unsafe { CStr::from_ptr(hex.as_ptr()) }
        .to_string_lossy()
        .into_owned())
}

pub fn parse_retry_after_ms(value: &str, now_unix_sec: Option<i64>) -> Option<i64> {
    let mut delay_ms: i64 = -1;
    let rc = unsafe {
        sys::wp_retry_after_parse(
            error::str_view(value),
            now_unix_sec.unwrap_or(-1),
            &mut delay_ms,
        )
    };
    (rc == sys::WP_OK && delay_ms >= 0).then_some(delay_ms)
}

pub fn lz4_compress(src: &[u8]) -> Result<Vec<u8>> {
    let mut owned = MaybeUninit::<sys::wp_owned_bytes_t>::zeroed();
    let mut err = error::ErrorGuard::new();
    let rc = unsafe {
        sys::wp_lz4_compress(
            error::bytes_view(src),
            null(),
            owned.as_mut_ptr(),
            err.as_mut_ptr(),
        )
    };
    let mut owned = unsafe { owned.assume_init() };
    if rc != sys::WP_OK {
        unsafe { sys::wp_owned_bytes_free(&mut owned) };
        return Err(err.into_error(rc));
    }
    let out = if owned.data.is_null() || owned.len == 0 {
        Vec::new()
    } else {
        unsafe { slice::from_raw_parts(owned.data, owned.len) }.to_vec()
    };
    unsafe { sys::wp_owned_bytes_free(&mut owned) };
    Ok(out)
}

pub fn lz4_decompress(src: &[u8], max_output_bytes: usize) -> Result<Vec<u8>> {
    let mut owned = MaybeUninit::<sys::wp_owned_bytes_t>::zeroed();
    let mut err = error::ErrorGuard::new();
    let rc = unsafe {
        sys::wp_lz4_decompress(
            error::bytes_view(src),
            max_output_bytes,
            null(),
            owned.as_mut_ptr(),
            err.as_mut_ptr(),
        )
    };
    let mut owned = unsafe { owned.assume_init() };
    if rc != sys::WP_OK {
        unsafe { sys::wp_owned_bytes_free(&mut owned) };
        return Err(err.into_error(rc));
    }
    let out = if owned.data.is_null() || owned.len == 0 {
        Vec::new()
    } else {
        unsafe { slice::from_raw_parts(owned.data, owned.len) }.to_vec()
    };
    unsafe { sys::wp_owned_bytes_free(&mut owned) };
    Ok(out)
}
