use std::ffi::{c_char, c_int, c_void, CStr};
use std::fmt;
use std::mem::MaybeUninit;
use std::ptr::{null, null_mut};
use std::slice;

use webaiprovider_sys as sys;

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum ProviderType {
    ChatGPT,
    Claude,
    Gemini,
    Grok,
}

impl ProviderType {
    fn to_raw(self) -> sys::wp_provider_type_t {
        match self {
            ProviderType::ChatGPT => sys::WP_PROVIDER_CHATGPT,
            ProviderType::Claude => sys::WP_PROVIDER_CLAUDE,
            ProviderType::Gemini => sys::WP_PROVIDER_GEMINI,
            ProviderType::Grok => sys::WP_PROVIDER_GROK,
        }
    }

    fn from_raw(raw: sys::wp_provider_type_t) -> Option<Self> {
        match raw {
            sys::WP_PROVIDER_CHATGPT => Some(ProviderType::ChatGPT),
            sys::WP_PROVIDER_CLAUDE => Some(ProviderType::Claude),
            sys::WP_PROVIDER_GEMINI => Some(ProviderType::Gemini),
            sys::WP_PROVIDER_GROK => Some(ProviderType::Grok),
            _ => None,
        }
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum Capability {
    Chat = sys::WP_CAP_CHAT as isize,
    Models = sys::WP_CAP_MODELS as isize,
    ChatBranch = sys::WP_CAP_CHAT_BRANCH as isize,
    DeepResearch = sys::WP_CAP_DEEP_RESEARCH as isize,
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
    fn from_raw(raw: sys::wp_lifecycle_state_t) -> Self {
        match raw {
            sys::WP_LIFECYCLE_CREATED => LifecycleState::Created,
            sys::WP_LIFECYCLE_OPENING => LifecycleState::Opening,
            sys::WP_LIFECYCLE_OPEN => LifecycleState::Open,
            sys::WP_LIFECYCLE_OPEN_FAILED => LifecycleState::OpenFailed,
            sys::WP_LIFECYCLE_CLOSING => LifecycleState::Closing,
            sys::WP_LIFECYCLE_CLOSED => LifecycleState::Closed,
            sys::WP_LIFECYCLE_CLOSE_FAILED => LifecycleState::CloseFailed,
            _ => LifecycleState::Closed,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WebAIError {
    pub status: i32,
    pub code: String,
    pub provider: String,
    pub http_status: u32,
    pub retry_after_ms: Option<i64>,
    pub message: String,
}

impl fmt::Display for WebAIError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "[{}] {}", self.code, self.message)
    }
}

impl std::error::Error for WebAIError {}

pub type Result<T> = std::result::Result<T, WebAIError>;

struct ErrorGuard(sys::wp_error_t);

impl ErrorGuard {
    fn new() -> Self {
        let mut raw = MaybeUninit::<sys::wp_error_t>::zeroed();
        unsafe {
            sys::wp_error_init(raw.as_mut_ptr());
            Self(raw.assume_init())
        }
    }

    fn as_mut_ptr(&mut self) -> *mut sys::wp_error_t {
        &mut self.0
    }

    fn into_error(&self, fallback_status: sys::wp_status_t) -> WebAIError {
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
            unsafe { CStr::from_ptr(sys::wp_status_code_name(fallback_status)) }
                .to_string_lossy()
                .into_owned()
        };
        WebAIError {
            status: self.0.status,
            code: if code.is_empty() {
                unsafe { CStr::from_ptr(sys::wp_status_code_name(fallback_status)) }
                    .to_string_lossy()
                    .into_owned()
            } else {
                code
            },
            provider,
            http_status: self.0.http_status,
            retry_after_ms: (self.0.retry_after_ms >= 0).then_some(self.0.retry_after_ms),
            message,
        }
    }
}

impl Drop for ErrorGuard {
    fn drop(&mut self) {
        unsafe { sys::wp_error_reset(&mut self.0) };
    }
}

#[inline]
fn str_view(s: &str) -> sys::wp_str_view_t {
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
fn bytes_view(b: &[u8]) -> sys::wp_bytes_view_t {
    sys::wp_bytes_view_t {
        data: if b.is_empty() { null() } else { b.as_ptr() },
        len: b.len(),
    }
}

pub fn abi_version() -> u32 {
    unsafe { sys::wp_abi_version() }
}

pub fn sentinel_fnv1a_utf8(input: &str) -> Result<String> {
    let mut hex = [0 as c_char; 9];
    let mut err = ErrorGuard::new();
    let rc = unsafe { sys::wp_sentinel_fnv1a_utf8(str_view(input), hex.as_mut_ptr(), err.as_mut_ptr()) };
    if rc != sys::WP_OK {
        return Err(err.into_error(rc));
    }
    Ok(unsafe { CStr::from_ptr(hex.as_ptr()) }
        .to_string_lossy()
        .into_owned())
}

fn owned_str_to_string(mut owned: sys::wp_owned_str_t) -> String {
    let out = if owned.data.is_null() || owned.len == 0 {
        String::new()
    } else {
        let bytes = unsafe { slice::from_raw_parts(owned.data as *const u8, owned.len) };
        String::from_utf8_lossy(bytes).into_owned()
    };
    unsafe { sys::wp_owned_str_free(&mut owned) };
    out
}

pub fn parse_retry_after_ms(value: &str, now_unix_sec: Option<i64>) -> Option<i64> {
    let mut delay_ms: i64 = -1;
    let rc = unsafe {
        sys::wp_retry_after_parse(str_view(value), now_unix_sec.unwrap_or(-1), &mut delay_ms)
    };
    (rc == sys::WP_OK && delay_ms >= 0).then_some(delay_ms)
}

pub fn lz4_compress(src: &[u8]) -> Result<Vec<u8>> {
    let mut owned = MaybeUninit::<sys::wp_owned_bytes_t>::zeroed();
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_lz4_compress(bytes_view(src), null(), owned.as_mut_ptr(), err.as_mut_ptr())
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
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_lz4_decompress(
            bytes_view(src),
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

pub struct Runtime {
    raw: *mut sys::wp_runtime_t,
}

impl Runtime {
    pub fn new() -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_runtime_create(null(), &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }
}

impl Drop for Runtime {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_runtime_destroy(self.raw) };
        }
    }
}

pub struct CancelToken {
    raw: *mut sys::wp_cancel_token_t,
}

impl CancelToken {
    pub fn new() -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_cancel_token_create(null(), &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn child(&self) -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_cancel_token_create_child(self.raw, null(), &mut raw, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn cancel(&self) {
        unsafe { sys::wp_cancel_token_cancel(self.raw) };
    }

    pub fn is_cancelled(&self) -> bool {
        unsafe { sys::wp_cancel_token_is_cancelled(self.raw) != 0 }
    }
}

impl Drop for CancelToken {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_cancel_token_destroy(self.raw) };
        }
    }
}

pub struct Account {
    raw: *mut sys::wp_account_t,
}

impl Account {
    pub fn from_cookies(
        runtime: &Runtime,
        provider: ProviderType,
        cookies: &[(&str, &str)],
    ) -> Result<Self> {
        let kvs: Vec<sys::wp_kv_t> = cookies
            .iter()
            .map(|(k, v)| sys::wp_kv_t {
                key: str_view(k),
                value: str_view(v),
            })
            .collect();
        let mut opts = MaybeUninit::<sys::wp_account_options_t>::zeroed();
        let opts = unsafe {
            sys::wp_account_options_init(opts.as_mut_ptr());
            let mut o = opts.assume_init();
            o.provider = provider.to_raw();
            o.cookies = sys::wp_kv_list_t {
                items: if kvs.is_empty() { null() } else { kvs.as_ptr() },
                count: kvs.len(),
            };
            o
        };
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_account_create(runtime.raw, &opts, &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn provider(&self) -> Option<ProviderType> {
        ProviderType::from_raw(unsafe { sys::wp_account_provider(self.raw) })
    }

    pub fn id(&self) -> String {
        let view = unsafe { sys::wp_account_id(self.raw) };
        if view.data.is_null() || view.len == 0 {
            return String::new();
        }
        let bytes = unsafe { slice::from_raw_parts(view.data as *const u8, view.len) };
        String::from_utf8_lossy(bytes).into_owned()
    }

    pub fn session_fingerprint(&self) -> Result<String> {
        let owned = MaybeUninit::<sys::wp_owned_str_t>::zeroed();
        let mut owned = unsafe { owned.assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_account_session_fingerprint(self.raw, &mut owned, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut owned) };
            return Err(err.into_error(rc));
        }
        let out = if owned.data.is_null() || owned.len == 0 {
            String::new()
        } else {
            let bytes = unsafe { slice::from_raw_parts(owned.data as *const u8, owned.len) };
            String::from_utf8_lossy(bytes).into_owned()
        };
        unsafe { sys::wp_owned_str_free(&mut owned) };
        Ok(out)
    }
}

impl Drop for Account {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_account_destroy(self.raw) };
        }
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum ToolKind {
    None,
    WebSearch,
    ImageGeneration,
    DeepResearch,
}

impl ToolKind {
    fn to_raw(self) -> sys::wp_tool_kind_t {
        match self {
            ToolKind::None => sys::WP_TOOL_NONE,
            ToolKind::WebSearch => sys::WP_TOOL_WEB_SEARCH,
            ToolKind::ImageGeneration => sys::WP_TOOL_IMAGE_GENERATION,
            ToolKind::DeepResearch => sys::WP_TOOL_DEEP_RESEARCH,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StreamEvent {
    pub kind: i32,
    pub operation_state: i32,
    pub part_id: String,
    pub text: String,
    pub metadata_json: String,
    pub research_status: i32,
}

#[derive(Debug, Clone)]
pub struct ClientOptions {
    pub origin_override: Option<String>,
    pub allow_private_ips: bool,
    pub verify_tls: bool,
}

impl Default for ClientOptions {
    fn default() -> Self {
        Self {
            origin_override: None,
            allow_private_ips: false,
            verify_tls: true,
        }
    }
}

pub struct Client {
    raw: *mut sys::wp_client_t,
}

pub struct ChatsView<'a> {
    client: &'a Client,
}

pub struct ModelsView<'a> {
    client: &'a Client,
}

pub struct ProjectsView<'a> {
    client: &'a Client,
}

pub struct AudioView<'a> {
    client: &'a Client,
}

pub struct ResearchView<'a> {
    client: &'a Client,
}

impl<'a> ChatsView<'a> {
    pub fn send_stream<F>(
        &self,
        prompt: &str,
        chat_id: Option<&str>,
        model: Option<&str>,
        tool: ToolKind,
        temporary: bool,
        cancel: Option<&CancelToken>,
        mut on_event: F,
    ) -> Result<()>
    where
        F: FnMut(StreamEvent) -> bool,
    {
        unsafe extern "C" fn cb<F>(ev: *const sys::wp_stream_event_t, userdata: *mut c_void) -> c_int
        where
            F: FnMut(StreamEvent) -> bool,
        {
            let f = &mut *(userdata as *mut F);
            let e = &*ev;
            let view_to_string = |v: sys::wp_str_view_t| {
                if v.data.is_null() || v.len == 0 {
                    String::new()
                } else {
                    String::from_utf8_lossy(slice::from_raw_parts(v.data as *const u8, v.len))
                        .into_owned()
                }
            };
            let parsed = StreamEvent {
                kind: e.kind,
                operation_state: e.operation_state,
                part_id: view_to_string(e.part_id),
                text: view_to_string(e.text),
                metadata_json: view_to_string(e.metadata_json),
                research_status: e.research_status,
            };
            if f(parsed) {
                0
            } else {
                1
            }
        }

        let mut opts = MaybeUninit::<sys::wp_chat_send_options_t>::zeroed();
        let mut o = unsafe {
            sys::wp_chat_send_options_init(opts.as_mut_ptr());
            opts.assume_init()
        };
        o.prompt = str_view(prompt);
        if let Some(cid) = chat_id {
            o.chat_id = str_view(cid);
        }
        if let Some(m) = model {
            o.model = str_view(m);
        }
        o.tool = tool.to_raw();
        o.temporary = u8::from(temporary);
        o.cancel_token = cancel.map_or(null_mut(), |c| c.raw);

        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_send_stream(
                self.client.raw,
                &o,
                Some(cb::<F>),
                (&mut on_event as *mut F).cast::<c_void>(),
                null_mut(),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn list_page(&self, cursor: Option<&str>, limit: u32) -> Result<String> {
        let owned = MaybeUninit::<sys::wp_owned_str_t>::zeroed();
        let mut err = ErrorGuard::new();
        let mut out = unsafe { owned.assume_init() };
        let rc = unsafe {
            sys::wp_chats_list_page(
                self.client.raw,
                str_view(cursor.unwrap_or("")),
                limit,
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }

    pub fn get(&self, chat_id: &str) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_get(self.client.raw, str_view(chat_id), &mut out, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }

    pub fn rename(&self, chat_id: &str, title: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_rename(
                self.client.raw,
                str_view(chat_id),
                str_view(title),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn delete(&self, chat_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_delete(self.client.raw, str_view(chat_id), err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn branch(&self, chat_id: &str, message_id: &str) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_branch(
                self.client.raw,
                str_view(chat_id),
                str_view(message_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }
}

impl<'a> ModelsView<'a> {
    pub fn list(&self, force_refresh: bool) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_models_list(
                self.client.raw,
                u8::from(force_refresh),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }
}

impl<'a> ProjectsView<'a> {
    pub fn list_page(&self, cursor: Option<&str>, limit: u32) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_list_page(
                self.client.raw,
                str_view(cursor.unwrap_or("")),
                limit,
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }
}

impl<'a> AudioView<'a> {
    pub fn limits(&self) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_audio_limits(self.client.raw, &mut out, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }
}

impl<'a> ResearchView<'a> {
    pub fn cancel(&self, session_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_research_cancel(self.client.raw, str_view(session_id), err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

impl Client {
    pub fn create(runtime: &Runtime, account: &Account) -> Result<Self> {
        Self::create_with_options(runtime, account, &ClientOptions::default())
    }

    pub fn create_with_options(
        runtime: &Runtime,
        account: &Account,
        options: &ClientOptions,
    ) -> Result<Self> {
        let mut opts = MaybeUninit::<sys::wp_client_options_t>::zeroed();
        let mut o = unsafe {
            sys::wp_client_options_init(opts.as_mut_ptr());
            opts.assume_init()
        };
        o.transport.allow_private_ips = u8::from(options.allow_private_ips);
        o.transport.verify_tls = u8::from(options.verify_tls);
        if let Some(origin) = options.origin_override.as_deref() {
            o.origin_override = str_view(origin);
        }
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_client_create(runtime.raw, account.raw, &o, &mut raw, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn open(&mut self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_client_open(self.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn close(&mut self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_client_close(self.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn chats(&self) -> ChatsView<'_> {
        ChatsView { client: self }
    }

    pub fn models(&self) -> ModelsView<'_> {
        ModelsView { client: self }
    }

    pub fn projects(&self) -> ProjectsView<'_> {
        ProjectsView { client: self }
    }

    pub fn audio(&self) -> AudioView<'_> {
        AudioView { client: self }
    }

    pub fn research(&self) -> ResearchView<'_> {
        ResearchView { client: self }
    }

    pub fn lifecycle_state(&self) -> LifecycleState {
        LifecycleState::from_raw(unsafe { sys::wp_client_lifecycle_state(self.raw) })
    }

    pub fn has_capability(&self, cap: Capability) -> bool {
        unsafe { sys::wp_client_has_capability(self.raw, cap as sys::wp_capability_t) != 0 }
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_client_destroy(self.raw) };
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SseFrame {
    pub event: String,
    pub data: String,
    pub id: Option<String>,
    pub retry_ms: Option<i64>,
}

pub struct SseDecoder {
    raw: *mut sys::wp_sse_decoder_t,
}

impl SseDecoder {
    pub fn new() -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_sse_decoder_create(null(), null(), &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn feed(&mut self, chunk: &[u8], final_chunk: bool) -> Result<Vec<SseFrame>> {
        unsafe extern "C" fn cb(frame: *const sys::wp_sse_frame_t, userdata: *mut c_void) -> c_int {
            let out = &mut *(userdata as *mut Vec<SseFrame>);
            let f = &*frame;
            let view_to_string = |v: sys::wp_str_view_t| {
                if v.data.is_null() || v.len == 0 {
                    String::new()
                } else {
                    String::from_utf8_lossy(slice::from_raw_parts(v.data as *const u8, v.len))
                        .into_owned()
                }
            };
            out.push(SseFrame {
                event: view_to_string(f.event),
                data: view_to_string(f.data),
                id: (f.has_id != 0).then(|| view_to_string(f.id)),
                retry_ms: (f.has_retry != 0).then_some(f.retry_ms),
            });
            0
        }

        let mut frames = Vec::new();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_sse_decoder_feed(
                self.raw,
                bytes_view(chunk),
                u8::from(final_chunk),
                Some(cb),
                (&mut frames as *mut Vec<SseFrame>).cast::<c_void>(),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(frames)
    }
}

impl Drop for SseDecoder {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_sse_decoder_destroy(self.raw) };
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn runtime_account_fingerprint_and_lifecycle() {
        assert_eq!(abi_version(), (1 << 16));
        assert_eq!(sentinel_fnv1a_utf8("seed-🚀").unwrap(), "91c6ee9b");

        let rt = Runtime::new().unwrap();
        let acc = Account::from_cookies(
            &rt,
            ProviderType::Gemini,
            &[("__Secure-1PSID", "psid-val"), ("SID", "sid-val")],
        )
        .unwrap();
        assert_eq!(acc.provider(), Some(ProviderType::Gemini));
        assert_eq!(acc.id().len(), 36);
        assert_eq!(
            acc.session_fingerprint().unwrap(),
            "13bd7debaa641c4a1654b4c5352357ad53dca20f8abe7b226f1a7f1512359166"
        );

        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let handle = std::thread::spawn(move || {
            use std::io::{Read, Write};
            let jspb_fixture = std::fs::read(concat!(
                env!("CARGO_MANIFEST_DIR"),
                "/../../../fixtures/providers/gemini_stream.jspb"
            ))
            .unwrap();
            for _ in 0..2 {
                let (mut sock, _) = listener.accept().unwrap();
                let mut req_buf = [0u8; 4096];
                let n = sock.read(&mut req_buf).unwrap_or(0);
                let req_str = String::from_utf8_lossy(&req_buf[..n]);
                if req_str.starts_with("GET /app") {
                    let body = b"\"SNlM0e\":\"tok-rs\",\"cfb2h\":\"bl-rs\",\"FdrFJe\":\"0\"";
                    let hdr = format!(
                        "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                        body.len()
                    );
                    sock.write_all(hdr.as_bytes()).unwrap();
                    sock.write_all(body).unwrap();
                } else {
                    let hdr = format!(
                        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                        jspb_fixture.len()
                    );
                    sock.write_all(hdr.as_bytes()).unwrap();
                    sock.write_all(&jspb_fixture).unwrap();
                }
            }
        });

        let mut client = Client::create_with_options(
            &rt,
            &acc,
            &ClientOptions {
                origin_override: Some(format!("http://127.0.0.1:{port}")),
                allow_private_ips: true,
                verify_tls: false,
            },
        )
        .unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Created);
        assert!(client.has_capability(Capability::DeepResearch));
        assert!(client.has_capability(Capability::Models));

        client.open().unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Open);
        let models = client.models().list(false).unwrap();
        assert!(models.contains("gemini-2.5-flash"));
        let limits = client.audio().limits().unwrap();
        assert!(limits.contains("gemini"));

        let mut output = String::new();
        let mut completed = false;
        client
            .chats()
            .send_stream("Hi Gemini", None, None, ToolKind::None, false, None, |ev| {
                if ev.kind == sys::WP_EVENT_OUTPUT_DELTA {
                    output.push_str(&ev.text);
                } else if ev.kind == sys::WP_EVENT_STATUS_TERMINAL
                    && ev.operation_state == sys::WP_OP_COMPLETED
                {
                    completed = true;
                }
                true
            })
            .unwrap();
        assert_eq!(output, "Hello Gemini!");
        assert!(completed);

        client.close().unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Closed);
        handle.join().unwrap();
    }

    #[test]
    fn cancel_token_hierarchy_and_sse_decoder() {
        let parent = CancelToken::new().unwrap();
        let child = parent.child().unwrap();
        assert!(!parent.is_cancelled());
        assert!(!child.is_cancelled());
        parent.cancel();
        assert!(child.is_cancelled());

        let mut sse = SseDecoder::new().unwrap();
        assert!(sse.feed(b"\xEF\xBB\xBFevent: delta\r", false).unwrap().is_empty());
        let frames = sse.feed(b"\ndata: hello\n\n", true).unwrap();
        assert_eq!(frames.len(), 1);
        assert_eq!(frames[0].event, "delta");
        assert_eq!(frames[0].data, "hello");

        assert_eq!(parse_retry_after_ms("4.25", None), Some(4250));
        assert_eq!(parse_retry_after_ms("bad", None), None);
        let compressed = lz4_compress(b"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa").unwrap();
        let plain = lz4_decompress(&compressed, 1024).unwrap();
        assert_eq!(plain, b"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    }
}
