//! Unified synchronous `WebAIProvider<P>` SDK backed by the C99 core library.

use std::ffi::c_void;
use std::fmt;
use std::marker::PhantomData;
use std::mem::MaybeUninit;
use std::ptr::{null, null_mut};
use std::sync::{Arc, OnceLock};

use crate::async_provider::AsyncWebAIProvider;
use crate::error::{
    bytes_view, owned_str_to_string, str_view, view_to_string, ErrorGuard, ErrorKind, Result,
    WebAIError,
};
use crate::events::EventBus;
use crate::models::{
    inspect_audio, query_items_json, resolve_model_selection_json, search_models_json, AccountInfo,
    AttachmentInfo, AudioConfig, AudioFormat, AudioInfo, AudioLimits, ChatPage, DownloadedResource,
    MatchMode, ModelCatalog, ProjectInfo, ProjectOptions, ProjectPage, ResearchSession, Response,
    SendOptions, TranscriptionEvent, TranscriptionEventKind, TranscriptionResult,
};
use crate::operation::MessageOperation;
use crate::providers::{
    ChatGPT, Claude, Gemini, Generic, Grok, ModelSelection, ProviderSpec, SupportsBranch,
    SupportsDeepResearch, SupportsMemoryShare, SupportsMoveToProject, SupportsProjects,
};
use crate::reactor::Reactor;
use crate::sys;
use crate::{Capability, LifecycleState, ProviderType};

struct RuntimeHandle(*mut sys::wp_runtime_t);

impl Drop for RuntimeHandle {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { sys::wp_runtime_destroy(self.0) };
        }
    }
}

unsafe impl Send for RuntimeHandle {}
unsafe impl Sync for RuntimeHandle {}

#[derive(Clone)]
pub struct Runtime {
    inner: Arc<RuntimeHandle>,
}

impl Runtime {
    pub fn shared() -> Result<Self> {
        static SHARED: OnceLock<Runtime> = OnceLock::new();
        if let Some(rt) = SHARED.get() {
            return Ok(rt.clone());
        }
        let created = Self::new()?;
        Ok(SHARED.get_or_init(|| created).clone())
    }

    pub fn new() -> Result<Self> {
        Self::with_worker_threads(0)
    }

    pub fn with_worker_threads(worker_threads: u32) -> Result<Self> {
        crate::require_core_abi();
        let mut opts = MaybeUninit::<sys::wp_runtime_options_t>::zeroed();
        let mut o = unsafe {
            sys::wp_runtime_options_init(opts.as_mut_ptr());
            opts.assume_init()
        };
        o.worker_threads = worker_threads;
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_runtime_create(&o, &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            inner: Arc::new(RuntimeHandle(raw)),
        })
    }

    pub fn raw(&self) -> *mut sys::wp_runtime_t {
        self.inner.0
    }
}

impl fmt::Debug for Runtime {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Runtime")
            .field("raw", &self.inner.0)
            .finish()
    }
}

#[derive(Debug)]
struct CancelTokenHandle(*mut sys::wp_cancel_token_t);

impl Drop for CancelTokenHandle {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { sys::wp_cancel_token_destroy(self.0) };
        }
    }
}

unsafe impl Send for CancelTokenHandle {}
unsafe impl Sync for CancelTokenHandle {}

#[derive(Debug, Clone)]
pub struct CancelToken {
    inner: Arc<CancelTokenHandle>,
}

impl CancelToken {
    pub fn new() -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_cancel_token_create(null_mut(), &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            inner: Arc::new(CancelTokenHandle(raw)),
        })
    }

    pub fn child(&self) -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_cancel_token_create_child(self.inner.0, null(), &mut raw, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            inner: Arc::new(CancelTokenHandle(raw)),
        })
    }

    pub fn cancel(&self) {
        unsafe { sys::wp_cancel_token_cancel(self.inner.0) };
    }

    pub fn is_cancelled(&self) -> bool {
        unsafe { sys::wp_cancel_token_is_cancelled(self.inner.0) != 0 }
    }

    pub fn raw(&self) -> *mut sys::wp_cancel_token_t {
        self.inner.0
    }
}

#[derive(Debug, Clone)]
pub struct AccountOptions {
    pub id: String,
    pub name: String,
    pub browser_selector: String,
    pub profile_id: String,
    pub is_active: bool,
}

impl Default for AccountOptions {
    fn default() -> Self {
        Self {
            id: String::new(),
            name: String::new(),
            browser_selector: String::new(),
            profile_id: String::new(),
            is_active: true,
        }
    }
}

struct AccountHandle(*mut sys::wp_account_t);

impl Drop for AccountHandle {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { sys::wp_account_destroy(self.0) };
        }
    }
}

unsafe impl Send for AccountHandle {}
unsafe impl Sync for AccountHandle {}

#[derive(Clone)]
pub struct Account {
    inner: Arc<AccountHandle>,
    _runtime: Runtime,
}

impl Account {
    pub fn from_cookies(
        runtime: &Runtime,
        provider: ProviderType,
        cookies: &[(&str, &str)],
        options: &AccountOptions,
    ) -> Result<Self> {
        let mut opts = MaybeUninit::<sys::wp_account_options_t>::zeroed();
        let mut o = unsafe {
            sys::wp_account_options_init(opts.as_mut_ptr());
            opts.assume_init()
        };
        o.provider = provider.to_raw();
        o.id = str_view(&options.id);
        o.name = str_view(&options.name);
        o.is_active = u8::from(options.is_active);
        let kvs: Vec<sys::wp_kv_t> = cookies
            .iter()
            .map(|(k, v)| sys::wp_kv_t {
                key: str_view(k),
                value: str_view(v),
            })
            .collect();
        o.cookies = sys::wp_kv_list_t {
            items: if kvs.is_empty() { null() } else { kvs.as_ptr() },
            count: kvs.len(),
        };
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_account_create(runtime.raw(), &o, &mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            inner: Arc::new(AccountHandle(raw)),
            _runtime: runtime.clone(),
        })
    }

    pub fn provider(&self) -> Option<ProviderType> {
        ProviderType::from_raw(unsafe { sys::wp_account_provider(self.inner.0) })
    }

    pub fn id(&self) -> String {
        view_to_string(unsafe { sys::wp_account_id(self.inner.0) })
    }

    pub fn session_fingerprint(&self) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_account_session_fingerprint(self.inner.0, &mut out, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }

    pub fn raw(&self) -> *mut sys::wp_account_t {
        self.inner.0
    }
}

impl fmt::Debug for Account {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Account")
            .field("provider", &self.provider())
            .field("id", &self.id())
            .finish()
    }
}

#[derive(Debug, Clone)]
pub struct ProviderOptions {
    pub origin_override: String,
    pub allow_private_ips: bool,
    pub verify_tls: bool,
    pub proxy_url: String,
    pub connect_timeout_ms: u32,
    pub read_timeout_ms: u32,
}

impl Default for ProviderOptions {
    fn default() -> Self {
        Self {
            origin_override: String::new(),
            allow_private_ips: false,
            verify_tls: true,
            proxy_url: String::new(),
            connect_timeout_ms: 0,
            read_timeout_ms: 0,
        }
    }
}

pub(crate) struct ProviderInner {
    pub(crate) raw: *mut sys::wp_client_t,
    pub(crate) runtime: Runtime,
    pub(crate) account: Account,
    pub(crate) events: EventBus,
}

impl Drop for ProviderInner {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_client_destroy(self.raw) };
            self.raw = null_mut();
        }
    }
}

unsafe impl Send for ProviderInner {}
unsafe impl Sync for ProviderInner {}

pub(crate) fn create_client_inner<P: ProviderSpec>(
    runtime: &Runtime,
    account: &Account,
    options: &ProviderOptions,
) -> Result<Arc<ProviderInner>> {
    if let Some(expected) = P::PROVIDER {
        if account.provider() != Some(expected) {
            return Err(WebAIError {
                status: sys::WP_ERR_INVALID_ARG,
                kind: ErrorKind::InvalidArg,
                code: "invalid_arg".to_string(),
                provider: expected.as_str().to_owned(),
                http_status: 0,
                retry_after_ms: None,
                message_submitted: None,
                capability: 0,
                fatal: true,
                message: format!(
                    "Account provider {:?} does not match {}",
                    account.provider(),
                    expected.as_str()
                ),
            });
        }
    }

    let mut opts = MaybeUninit::<sys::wp_client_options_t>::zeroed();
    let mut o = unsafe {
        sys::wp_client_options_init(opts.as_mut_ptr());
        opts.assume_init()
    };
    o.origin_override = str_view(&options.origin_override);
    o.transport.allow_private_ips = u8::from(options.allow_private_ips);
    o.transport.verify_tls = u8::from(options.verify_tls);
    if !options.proxy_url.is_empty() {
        o.transport.proxy_url = str_view(&options.proxy_url);
    }
    if options.connect_timeout_ms > 0 {
        o.transport.connect_timeout_ms = options.connect_timeout_ms;
    }
    if options.read_timeout_ms > 0 {
        o.transport.read_timeout_ms = options.read_timeout_ms;
    }

    let mut raw = null_mut();
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_client_create(runtime.raw(), account.raw(), &o, &mut raw, err.as_mut_ptr())
    };
    if rc != sys::WP_OK || raw.is_null() {
        return Err(err.into_error(rc));
    }
    Ok(Arc::new(ProviderInner {
        raw,
        runtime: runtime.clone(),
        account: account.clone(),
        events: EventBus::new(),
    }))
}

pub(crate) fn owned_out_to_string(
    rc: sys::wp_status_t,
    mut out: sys::wp_owned_str_t,
    err: &ErrorGuard,
) -> Result<String> {
    if rc != sys::WP_OK {
        unsafe { sys::wp_owned_str_free(&mut out) };
        return Err(err.into_error(rc));
    }
    Ok(owned_str_to_string(out))
}

pub(crate) fn build_native_audio_config(cfg: &AudioConfig) -> sys::wp_audio_config_t {
    sys::wp_audio_config_t {
        struct_size: std::mem::size_of::<sys::wp_audio_config_t>() as u32,
        format: cfg.format.to_raw(),
        sample_rate_hz: cfg.sample_rate_hz,
        channels: cfg.channels,
        bits_per_sample: cfg.bits_per_sample,
        language_hint: str_view(cfg.language_hint.as_deref().unwrap_or("")),
        timeout_ms: cfg.timeout_ms.unwrap_or(0),
    }
}

pub(crate) fn parse_native_audio_event(
    ev: *const sys::wp_transcription_event_t,
) -> TranscriptionEvent {
    let e = unsafe { &*ev };
    let opt_i64 = |v: i64| if v >= 0 { Some(v) } else { None };
    TranscriptionEvent {
        kind: TranscriptionEventKind::from_raw(e.kind),
        text: view_to_string(e.text),
        utterance_id: view_to_string(e.utterance_id),
        language: view_to_string(e.language),
        error_message: view_to_string(e.error_message),
        is_final: e.is_final != 0,
        revision: opt_i64(e.revision),
        audio_start_ms: opt_i64(e.audio_start_ms),
        audio_duration_ms: opt_i64(e.audio_duration_ms),
        session_expires_at_ms: opt_i64(e.session_expires_at_ms),
    }
}

/// Unified synchronous provider SDK mirroring Python's `WebAIProvider`.
pub struct WebAIProvider<P: ProviderSpec = Generic> {
    inner: Arc<ProviderInner>,
    _marker: PhantomData<P>,
}

impl<P: ProviderSpec> Clone for WebAIProvider<P> {
    fn clone(&self) -> Self {
        Self {
            inner: Arc::clone(&self.inner),
            _marker: PhantomData,
        }
    }
}

impl<P: ProviderSpec> WebAIProvider<P> {
    pub fn create(runtime: &Runtime, account: &Account) -> Result<Self> {
        Self::create_with_options(runtime, account, &ProviderOptions::default())
    }

    pub fn create_with_options(
        runtime: &Runtime,
        account: &Account,
        options: &ProviderOptions,
    ) -> Result<Self> {
        let inner = create_client_inner::<P>(runtime, account, options)?;
        Ok(Self {
            inner,
            _marker: PhantomData,
        })
    }

    /// Upgrade this synchronous provider handle onto the shared A2 [`Reactor`].
    pub fn into_async(self) -> Result<AsyncWebAIProvider<P>> {
        let reactor = Reactor::shared(&self.inner.runtime)?;
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_client_attach_reactor(self.inner.raw, reactor.raw(), err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(AsyncWebAIProvider::from_inner(self.inner, reactor))
    }

    pub fn open(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_client_open(self.inner.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.inner.events.emit("provider.opened", None, None, "{}");
        Ok(())
    }

    pub fn close(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_client_close(self.inner.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.inner.events.emit("provider.closed", None, None, "{}");
        Ok(())
    }

    pub fn lifecycle_state(&self) -> LifecycleState {
        LifecycleState::from_raw(unsafe { sys::wp_client_lifecycle_state(self.inner.raw) })
    }

    pub fn provider(&self) -> Option<ProviderType> {
        ProviderType::from_raw(unsafe { sys::wp_client_provider(self.inner.raw) })
    }

    pub fn capabilities(&self) -> u64 {
        unsafe { sys::wp_client_capabilities(self.inner.raw) }
    }

    pub fn has_capability(&self, cap: Capability) -> bool {
        unsafe { sys::wp_client_has_capability(self.inner.raw, cap as sys::wp_capability_t) != 0 }
    }

    pub fn verify_account(&self) -> Result<AccountInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_account_verify(self.inner.raw, &mut out, err.as_mut_ptr()) };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(AccountInfo { raw_json: raw })
    }

    pub fn ask(&self, prompt: &str, selection: impl Into<ModelSelection>) -> Result<Response> {
        let opts = SendOptions::new().model(selection);
        self.chats().create_operation(prompt, &opts)?.start()
    }

    pub fn ask_default(&self, prompt: &str) -> Result<Response> {
        let opts = SendOptions::new();
        self.chats().create_operation(prompt, &opts)?.start()
    }

    pub fn events(&self) -> &EventBus {
        &self.inner.events
    }

    pub fn runtime(&self) -> &Runtime {
        &self.inner.runtime
    }

    pub fn account(&self) -> &Account {
        &self.inner.account
    }

    pub fn raw(&self) -> *mut sys::wp_client_t {
        self.inner.raw
    }

    pub fn chats(&self) -> ChatsCollection<'_, P> {
        ChatsCollection { provider: self }
    }

    pub fn projects(&self) -> ProjectsCollection<'_, P>
    where
        P: SupportsProjects,
    {
        ProjectsCollection { provider: self }
    }

    pub fn models(&self) -> ModelsCollection<'_> {
        ModelsCollection {
            raw: self.inner.raw,
            _lifetime: PhantomData,
        }
    }

    pub fn audio(&self) -> Audio<'_> {
        Audio {
            raw: self.inner.raw,
            _lifetime: PhantomData,
        }
    }

    pub fn research(&self) -> Research<'_>
    where
        P: SupportsDeepResearch,
    {
        Research {
            raw: self.inner.raw,
            _lifetime: PhantomData,
        }
    }
}

pub struct ChatsCollection<'a, P: ProviderSpec> {
    provider: &'a WebAIProvider<P>,
}

impl<'a, P: ProviderSpec> ChatsCollection<'a, P> {
    pub fn list_page(&self, cursor: &str, limit: u32) -> Result<ChatPage> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_list_page(
                self.provider.inner.raw,
                str_view(cursor),
                limit,
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ChatPage::from_json(raw))
    }

    pub fn list_all_with_projects(
        &self,
        limit: u32,
        project_limit: u32,
        page_size: u32,
        max_pages: u32,
        cancel: Option<&CancelToken>,
    ) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_list_all_with_projects(
                self.provider.inner.raw,
                if limit == 0 { 1_000_000 } else { limit },
                if project_limit == 0 {
                    1_000
                } else {
                    project_limit
                },
                page_size,
                max_pages,
                cancel.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        owned_out_to_string(rc, out, &err)
    }

    pub fn search(
        &self,
        items_json: &str,
        query: &str,
        mode: MatchMode,
        require_single: bool,
        limit: u32,
    ) -> Result<String> {
        query_items_json(items_json, query, mode, require_single, limit)
    }

    pub fn get(&self, chat_id: &str) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_get(
                self.provider.inner.raw,
                str_view(chat_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        owned_out_to_string(rc, out, &err)
    }

    pub fn prepare(&self, chat_id: &str) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_prepare(
                self.provider.inner.raw,
                str_view(chat_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        owned_out_to_string(rc, out, &err)
    }

    pub fn create_operation(&self, prompt: &str, opts: &SendOptions) -> Result<MessageOperation> {
        MessageOperation::create(self.provider.inner.raw, prompt, opts)
    }

    pub fn send(&self, prompt: &str, opts: &SendOptions) -> Result<Response> {
        self.create_operation(prompt, opts)?.start()
    }

    pub fn chat(&self, chat_id: impl Into<String>) -> Chat<'a, P> {
        Chat {
            provider: self.provider,
            id: chat_id.into(),
        }
    }
}

pub struct Chat<'a, P: ProviderSpec> {
    provider: &'a WebAIProvider<P>,
    id: String,
}

impl<'a, P: ProviderSpec> Chat<'a, P> {
    pub fn id(&self) -> &str {
        &self.id
    }

    pub fn get(&self) -> Result<String> {
        self.provider.chats().get(&self.id)
    }

    pub fn prepare(&self) -> Result<String> {
        self.provider.chats().prepare(&self.id)
    }

    pub fn rename(&self, title: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_rename(
                self.provider.inner.raw,
                str_view(&self.id),
                str_view(title),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn delete(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_delete(
                self.provider.inner.raw,
                str_view(&self.id),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn download_resource(&self, resource_uri: &str) -> Result<DownloadedResource> {
        let mut out_bytes = unsafe { MaybeUninit::<sys::wp_owned_bytes_t>::zeroed().assume_init() };
        let mut out_mime = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_download_resource(
                self.provider.inner.raw,
                str_view(&self.id),
                str_view(resource_uri),
                &mut out_bytes,
                &mut out_mime,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe {
                sys::wp_owned_bytes_free(&mut out_bytes);
                sys::wp_owned_str_free(&mut out_mime);
            }
            return Err(err.into_error(rc));
        }
        let data = if out_bytes.data.is_null() || out_bytes.len == 0 {
            Vec::new()
        } else {
            unsafe { std::slice::from_raw_parts(out_bytes.data, out_bytes.len).to_vec() }
        };
        unsafe { sys::wp_owned_bytes_free(&mut out_bytes) };
        let mime_type = owned_str_to_string(out_mime);
        Ok(DownloadedResource {
            bytes: data,
            mime_type,
        })
    }

    pub fn send(&self, prompt: &str, mut opts: SendOptions) -> Result<Response> {
        opts.chat_id = self.id.clone();
        self.provider.chats().send(prompt, &opts)
    }

    pub fn ask(&self, prompt: &str) -> Result<Response> {
        self.send(prompt, SendOptions::new())
    }

    pub fn branch(&self, message_id: &str) -> Result<String>
    where
        P: SupportsBranch,
    {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_branch(
                self.provider.inner.raw,
                str_view(&self.id),
                str_view(message_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        owned_out_to_string(rc, out, &err)
    }

    pub fn move_to(&self, project_id: Option<&str>) -> Result<()>
    where
        P: SupportsMoveToProject,
    {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_move_to_project(
                self.provider.inner.raw,
                str_view(&self.id),
                str_view(project_id.unwrap_or("")),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

pub struct ProjectsCollection<'a, P: ProviderSpec> {
    provider: &'a WebAIProvider<P>,
}

impl<'a, P: ProviderSpec + SupportsProjects> ProjectsCollection<'a, P> {
    pub fn list_page(&self, cursor: &str, limit: u32) -> Result<ProjectPage> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_list_page(
                self.provider.inner.raw,
                str_view(cursor),
                limit,
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ProjectPage::from_json(raw))
    }

    pub fn get(&self, project_id: &str) -> Result<ProjectInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_get(
                self.provider.inner.raw,
                str_view(project_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ProjectInfo::from_json(raw))
    }

    pub fn create(&self, name: &str, instructions: &str) -> Result<ProjectInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_create(
                self.provider.inner.raw,
                str_view(name),
                str_view(instructions),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ProjectInfo::from_json(raw))
    }

    pub fn create_with_memory_share(
        &self,
        name: &str,
        instructions: &str,
        memory_share: bool,
    ) -> Result<ProjectInfo>
    where
        P: SupportsMemoryShare,
    {
        let mut opts = unsafe {
            let mut m = MaybeUninit::<sys::wp_project_create_options_t>::zeroed();
            sys::wp_project_create_options_init(m.as_mut_ptr());
            m.assume_init()
        };
        opts.memory_share = u8::from(memory_share);
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_create_with_options(
                self.provider.inner.raw,
                str_view(name),
                str_view(instructions),
                &opts,
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ProjectInfo::from_json(raw))
    }

    pub fn options(&self) -> Result<ProjectOptions> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_options(self.provider.inner.raw, &mut out, err.as_mut_ptr())
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ProjectOptions::from_json(raw))
    }

    pub fn project(&self, project_id: impl Into<String>) -> Project<'a, P> {
        Project {
            provider: self.provider,
            id: project_id.into(),
        }
    }
}

pub struct Project<'a, P: ProviderSpec> {
    provider: &'a WebAIProvider<P>,
    id: String,
}

impl<'a, P: ProviderSpec + SupportsProjects> Project<'a, P> {
    pub fn id(&self) -> &str {
        &self.id
    }

    pub fn get(&self) -> Result<ProjectInfo> {
        self.provider.projects().get(&self.id)
    }

    pub fn update(&self, name: &str, instructions: &str) -> Result<ProjectInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_update(
                self.provider.inner.raw,
                str_view(&self.id),
                str_view(name),
                str_view(instructions),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ProjectInfo::from_json(raw))
    }

    pub fn delete(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_delete(
                self.provider.inner.raw,
                str_view(&self.id),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn list_chats(&self, limit: u32, cursor: &str) -> Result<ChatPage> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_list_chats(
                self.provider.inner.raw,
                str_view(&self.id),
                limit,
                str_view(cursor),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ChatPage::from_json(raw))
    }

    pub fn list_attachments(&self) -> Result<Vec<AttachmentInfo>> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_attachments_list(
                self.provider.inner.raw,
                str_view(&self.id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(AttachmentInfo::list_from_json(&raw))
    }

    pub fn upload_attachment(
        &self,
        filename: &str,
        mime_type: &str,
        data: &[u8],
    ) -> Result<AttachmentInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_attachments_upload(
                self.provider.inner.raw,
                str_view(&self.id),
                str_view(filename),
                str_view(mime_type),
                bytes_view(data),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(AttachmentInfo::from_json(raw))
    }

    pub fn delete_attachment(&self, attachment_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_attachments_delete(
                self.provider.inner.raw,
                str_view(&self.id),
                str_view(attachment_id),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

pub struct ModelsCollection<'a> {
    raw: *mut sys::wp_client_t,
    _lifetime: PhantomData<&'a ()>,
}

impl<'a> ModelsCollection<'a> {
    pub fn list_json(&self, force_refresh: bool) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_models_list(
                self.raw,
                u8::from(force_refresh),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        owned_out_to_string(rc, out, &err)
    }

    pub fn list(&self, force_refresh: bool) -> Result<ModelCatalog> {
        Ok(ModelCatalog::from_json(self.list_json(force_refresh)?))
    }

    pub fn search(
        &self,
        catalog_json: &str,
        query: &str,
        mode: MatchMode,
        require_single: bool,
    ) -> Result<String> {
        search_models_json(catalog_json, query, mode, require_single)
    }

    pub fn resolve(
        &self,
        catalog_json: &str,
        selection: &ModelSelection,
        static_fallback_json: &str,
    ) -> Result<String> {
        resolve_model_selection_json(
            catalog_json,
            selection.model.as_deref().unwrap_or(""),
            selection.effort.as_deref().unwrap_or(""),
            static_fallback_json,
        )
    }
}

struct AudioCallbackBox {
    cb: Box<dyn FnMut(TranscriptionEvent) + Send>,
}

unsafe extern "C" fn sync_audio_event_trampoline(
    ev: *const sys::wp_transcription_event_t,
    ud: *mut c_void,
) {
    if ev.is_null() || ud.is_null() {
        return;
    }
    let b = &mut *(ud as *mut AudioCallbackBox);
    (b.cb)(parse_native_audio_event(ev));
}

pub struct AudioStream {
    raw: *mut sys::wp_audio_stream_t,
    _cb: Option<Box<AudioCallbackBox>>,
}

unsafe impl Send for AudioStream {}
unsafe impl Sync for AudioStream {}

impl Drop for AudioStream {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_audio_stream_destroy(self.raw) };
            self.raw = null_mut();
        }
    }
}

impl AudioStream {
    pub fn push(&self, audio_bytes: &[u8]) -> Result<()> {
        let mut err = ErrorGuard::new();
        let ptr = if audio_bytes.is_empty() {
            null()
        } else {
            audio_bytes.as_ptr()
        };
        let rc = unsafe {
            sys::wp_audio_stream_push(self.raw, ptr, audio_bytes.len(), err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn finish(&self) -> Result<TranscriptionResult> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_audio_stream_finish(self.raw, &mut out, err.as_mut_ptr()) };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(TranscriptionResult::from_json(raw))
    }

    pub fn cancel(&self) {
        let mut err = ErrorGuard::new();
        let _ = unsafe { sys::wp_audio_stream_cancel(self.raw, err.as_mut_ptr()) };
    }
}

pub struct Audio<'a> {
    raw: *mut sys::wp_client_t,
    _lifetime: PhantomData<&'a ()>,
}

impl<'a> Audio<'a> {
    pub fn limits(&self) -> Result<AudioLimits> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_audio_limits(self.raw, &mut out, err.as_mut_ptr()) };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(AudioLimits::from_json(raw))
    }

    pub fn inspect(
        &self,
        bytes: &[u8],
        filename: &str,
        format_hint: Option<AudioFormat>,
        sample_rate_hz: u32,
        channels: u16,
    ) -> Result<AudioInfo> {
        inspect_audio(bytes, filename, format_hint, sample_rate_hz, channels)
    }

    pub fn validate(
        &self,
        bytes: &[u8],
        filename: &str,
        format_hint: Option<AudioFormat>,
        sample_rate_hz: u32,
        channels: u16,
    ) -> Result<AudioInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let ptr = if bytes.is_empty() {
            null()
        } else {
            bytes.as_ptr()
        };
        let fmt = format_hint.map_or(sys::WP_AUDIO_UNKNOWN, |f| f.to_raw());
        let rc = unsafe {
            sys::wp_audio_validate(
                self.raw,
                ptr,
                bytes.len(),
                str_view(filename),
                fmt,
                sample_rate_hz,
                channels,
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(crate::models::parse_audio_info_json(&raw, bytes.len()))
    }

    pub fn transcribe(
        &self,
        audio_bytes: &[u8],
        config: &AudioConfig,
        cancel: Option<&CancelToken>,
    ) -> Result<TranscriptionResult> {
        let cfg = build_native_audio_config(config);
        let ptr = if audio_bytes.is_empty() {
            null()
        } else {
            audio_bytes.as_ptr()
        };
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_audio_transcribe(
                self.raw,
                ptr,
                audio_bytes.len(),
                &cfg,
                cancel.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(TranscriptionResult::from_json(raw))
    }

    pub fn open_stream<F>(
        &self,
        config: &AudioConfig,
        on_event: F,
        cancel: Option<&CancelToken>,
    ) -> Result<AudioStream>
    where
        F: FnMut(TranscriptionEvent) + Send + 'static,
    {
        let cfg = build_native_audio_config(config);
        let mut cb_box = Box::new(AudioCallbackBox {
            cb: Box::new(on_event),
        });
        let ud = (&mut *cb_box) as *mut AudioCallbackBox as *mut c_void;
        let mut raw_stream: *mut sys::wp_audio_stream_t = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_audio_open_stream(
                self.raw,
                &cfg,
                Some(sync_audio_event_trampoline),
                ud,
                cancel.map_or(null_mut(), |c| c.raw()),
                &mut raw_stream,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK || raw_stream.is_null() {
            return Err(err.into_error(rc));
        }
        Ok(AudioStream {
            raw: raw_stream,
            _cb: Some(cb_box),
        })
    }
}

pub struct Research<'a> {
    raw: *mut sys::wp_client_t,
    _lifetime: PhantomData<&'a ()>,
}

impl<'a> Research<'a> {
    pub fn start(
        &self,
        prompt: &str,
        chat_id: &str,
        model_id: &str,
        cancel: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_research_start(
                self.raw,
                str_view(prompt),
                str_view(chat_id),
                str_view(model_id),
                cancel.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ResearchSession::from_json(raw))
    }

    pub fn approve(
        &self,
        session_id: &str,
        chat_id: &str,
        cancel: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_research_approve(
                self.raw,
                str_view(session_id),
                str_view(chat_id),
                cancel.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ResearchSession::from_json(raw))
    }

    pub fn poll(
        &self,
        session_id: &str,
        chat_id: &str,
        cancel: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_research_poll(
                self.raw,
                str_view(session_id),
                str_view(chat_id),
                cancel.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        let raw = owned_out_to_string(rc, out, &err)?;
        Ok(ResearchSession::from_json(raw))
    }

    pub fn cancel(&self, session_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_research_cancel(self.raw, str_view(session_id), err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

pub struct SentinelRuntime {
    raw: *mut sys::wp_sentinel_runtime_t,
}

unsafe impl Send for SentinelRuntime {}
unsafe impl Sync for SentinelRuntime {}

impl Drop for SentinelRuntime {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_sentinel_runtime_destroy(self.raw) };
        }
    }
}

impl SentinelRuntime {
    pub fn new() -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_sentinel_runtime_create(&mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK || raw.is_null() {
            return Err(err.into_error(rc));
        }
        Ok(Self { raw })
    }

    pub fn build_requirement_token(
        &self,
        persona: &str,
        flow: &str,
        user_agent: &str,
    ) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_sentinel_runtime_build_requirement_token(
                self.raw,
                str_view(persona),
                str_view(flow),
                str_view(user_agent),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        owned_out_to_string(rc, out, &err)
    }

    pub fn solve_challenge(
        &self,
        req_json: &str,
        user_agent: &str,
        cached_token: &str,
    ) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_sentinel_runtime_solve_challenge(
                self.raw,
                str_view(req_json),
                str_view(user_agent),
                str_view(cached_token),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        owned_out_to_string(rc, out, &err)
    }

    pub fn clear(&self) {
        let _ = unsafe { sys::wp_sentinel_runtime_clear(self.raw) };
    }
}

pub type ChatGPTWebAIProvider = WebAIProvider<ChatGPT>;
pub type ClaudeWebAIProvider = WebAIProvider<Claude>;
pub type GeminiWebAIProvider = WebAIProvider<Gemini>;
pub type GrokWebAIProvider = WebAIProvider<Grok>;
