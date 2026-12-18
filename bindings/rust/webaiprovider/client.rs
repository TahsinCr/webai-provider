use std::ffi::{c_int, c_void};
use std::fmt;
use std::mem::MaybeUninit;
use std::path::Path;
use std::ptr::{null, null_mut};
use std::sync::{Arc, OnceLock};

use crate::async_client::AsyncClient;
use crate::models::{
    AccountInfo, AttachmentInfo, AttachmentInput, AudioConfig, AudioLimits, ChatPage,
    DownloadedResource, MessageAction, ModelCatalog, ProjectInfo, ProjectOptions, ProjectPage,
    ResearchSession, Response, TranscriptionEvent, TranscriptionEventKind, TranscriptionResult,
};
use crate::store::{CredentialStore, FileCredentialStore};
use crate::sys;

use crate::error::{owned_str_to_string, str_view, view_to_string, ErrorGuard, ErrorKind, Result, WebAIError};
use crate::stream::{
    OperationState, ResearchStatus, StreamEvent, StreamEventKind, TimingSnapshot, ToolKind,
};
use crate::{Capability, LifecycleState, ProviderType};

struct RuntimeHandle(*mut sys::wp_runtime_t);

impl Drop for RuntimeHandle {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { sys::wp_runtime_destroy(self.0) };
        }
    }
}

// SAFETY: `wp_runtime` is immutable once constructed (`allocator`, `worker_threads`), and
// `wp_runtime_destroy` is only called when the final `Arc<RuntimeHandle>` drops.
unsafe impl Send for RuntimeHandle {}
unsafe impl Sync for RuntimeHandle {}

#[derive(Clone)]
pub struct Runtime {
    inner: Arc<RuntimeHandle>,
}

impl Runtime {
    /// Returns a process-wide shared default [`Runtime`], lazily initialized on first use.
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

// SAFETY: `CancelToken` wraps a thread-safe `std::shared_ptr<CancelTokenState>` protected by
// `std::mutex` and atomic flags in native C++.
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
        let rc = unsafe { sys::wp_cancel_token_create(null(), &mut raw, err.as_mut_ptr()) };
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

#[derive(Debug, Clone, Default)]
pub struct AccountOptions<'a> {
    pub id: Option<&'a str>,
    pub name: Option<&'a str>,
    pub is_active: bool,
}

struct AccountHandle(*mut sys::wp_account_t);

impl Drop for AccountHandle {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { sys::wp_account_destroy(self.0) };
        }
    }
}

// SAFETY: `wp_account` fields are immutable after creation; read accessors and SHA-256
// fingerprinting do not mutate internal state.
unsafe impl Send for AccountHandle {}
unsafe impl Sync for AccountHandle {}

#[derive(Clone)]
pub struct Account {
    inner: Arc<AccountHandle>,
}

impl Account {
    pub fn from_cookies(
        runtime: &Runtime,
        provider: ProviderType,
        cookies: &[(&str, &str)],
    ) -> Result<Self> {
        Self::with_options(
            runtime,
            provider,
            cookies,
            &AccountOptions {
                id: None,
                name: None,
                is_active: true,
            },
        )
    }

    /// Create an account using the shared process-wide [`Runtime`] from any cookie iterator.
    pub fn from_shared_cookies<I, K, V>(provider: ProviderType, cookies: I) -> Result<Self>
    where
        I: IntoIterator<Item = (K, V)>,
        K: AsRef<str>,
        V: AsRef<str>,
    {
        let rt = Runtime::shared()?;
        Self::from_kv_iter(&rt, provider, cookies, &AccountOptions { is_active: true, ..Default::default() })
    }

    /// Create an account from an arbitrary cookie key/value iterator with explicit runtime & options.
    pub fn from_kv_iter<I, K, V>(
        runtime: &Runtime,
        provider: ProviderType,
        cookies: I,
        options: &AccountOptions<'_>,
    ) -> Result<Self>
    where
        I: IntoIterator<Item = (K, V)>,
        K: AsRef<str>,
        V: AsRef<str>,
    {
        let owned: Vec<(String, String)> = cookies
            .into_iter()
            .map(|(k, v)| (k.as_ref().to_owned(), v.as_ref().to_owned()))
            .collect();
        let pairs: Vec<(&str, &str)> = owned
            .iter()
            .map(|(k, v)| (k.as_str(), v.as_str()))
            .collect();
        Self::with_options(runtime, provider, &pairs, options)
    }

    /// Load credentials from a [`CredentialStore`] and build an [`Account`] on the shared [`Runtime`].
    pub fn from_store<S: CredentialStore + ?Sized>(
        store: &S,
        provider: ProviderType,
        id: &str,
    ) -> Result<Self> {
        let rt = Runtime::shared()?;
        Self::from_store_with_runtime(&rt, store, provider, id)
    }

    /// Load credentials from a [`CredentialStore`] onto an explicit [`Runtime`].
    pub fn from_store_with_runtime<S: CredentialStore + ?Sized>(
        runtime: &Runtime,
        store: &S,
        provider: ProviderType,
        id: &str,
    ) -> Result<Self> {
        let stored = store.load(provider, id)?.ok_or_else(|| WebAIError {
            status: sys::WP_ERR_PROFILE_SESSION_NOT_FOUND,
            kind: ErrorKind::ProfileSessionNotFound,
            code: "profile_session_not_found".to_string(),
            provider: provider.as_str().to_string(),
            http_status: 0,
            retry_after_ms: None,
            message_submitted: None,
            capability: 0,
            fatal: true,
            message: format!("No stored session found for {}:{}", provider.as_str(), id),
        })?;
        let opts = AccountOptions {
            id: Some(&stored.id),
            name: (!stored.name.is_empty()).then_some(stored.name.as_str()),
            is_active: true,
        };
        Self::from_kv_iter(
            runtime,
            provider,
            stored.cookies.iter().map(|(k, v)| (k.as_str(), v.as_str())),
            &opts,
        )
    }

    /// Load credentials from a JSON credential file on disk (`FileCredentialStore`).
    pub fn from_file(path: impl AsRef<Path>, provider: ProviderType, id: &str) -> Result<Self> {
        let store = FileCredentialStore::new(path.as_ref().to_path_buf());
        Self::from_store(&store, provider, id)
    }

    pub fn with_options(
        runtime: &Runtime,
        provider: ProviderType,
        cookies: &[(&str, &str)],
        options: &AccountOptions<'_>,
    ) -> Result<Self> {
        let kvs: Vec<sys::wp_kv_t> = cookies
            .iter()
            .map(|(k, v)| sys::wp_kv_t {
                key: str_view(k),
                value: str_view(v),
            })
            .collect();
        let mut opts = MaybeUninit::<sys::wp_account_options_t>::zeroed();
        let mut o = unsafe {
            sys::wp_account_options_init(opts.as_mut_ptr());
            opts.assume_init()
        };
        o.provider = provider.to_raw();
        if let Some(id) = options.id {
            o.id = str_view(id);
        }
        if let Some(name) = options.name {
            o.name = str_view(name);
        }
        o.is_active = u8::from(options.is_active);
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
        })
    }

    pub fn raw(&self) -> *mut sys::wp_account_t {
        self.inner.0
    }

    pub fn provider(&self) -> Option<ProviderType> {
        ProviderType::from_raw(unsafe { sys::wp_account_provider(self.inner.0) })
    }

    pub fn id(&self) -> String {
        view_to_string(unsafe { sys::wp_account_id(self.inner.0) })
    }

    pub fn name(&self) -> String {
        view_to_string(unsafe { sys::wp_account_name(self.inner.0) })
    }

    pub fn session_fingerprint(&self) -> Result<String> {
        let owned = MaybeUninit::<sys::wp_owned_str_t>::zeroed();
        let mut owned = unsafe { owned.assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_account_session_fingerprint(self.inner.0, &mut owned, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut owned) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(owned))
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
pub struct ClientOptions {
    pub origin_override: Option<String>,
    pub allow_private_ips: bool,
    pub verify_tls: bool,
    pub connect_timeout_ms: Option<u32>,
    pub read_timeout_ms: Option<u32>,
    pub proxy_url: Option<String>,
}

impl Default for ClientOptions {
    fn default() -> Self {
        Self {
            origin_override: None,
            allow_private_ips: false,
            verify_tls: true,
            connect_timeout_ms: None,
            read_timeout_ms: None,
            proxy_url: None,
        }
    }
}

#[derive(Debug, Clone, Default)]
pub struct ChatSendOptions<'a> {
    pub chat_id: Option<&'a str>,
    pub model: Option<&'a str>,
    pub effort: Option<&'a str>,
    pub tool: ToolKind,
    pub tool_timeout_ms: u32,
    pub temporary: bool,
    pub cancel_token: Option<&'a CancelToken>,
    pub action: MessageAction,
    pub target_message_id: Option<&'a str>,
    pub project_id: Option<&'a str>,
    pub attachments: &'a [AttachmentInput],
}

pub struct Client {
    pub(crate) raw: *mut sys::wp_client_t,
    pub(crate) routes: crate::operation::Routes,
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
    pub fn ask(&self, text: impl Into<String>) -> Result<crate::MessageOperation<'a>> {
        self.send(text).operation()
    }

    /// Merge the top-level list and project chats in stable order.
    pub fn list_with_projects(&self, limit: usize) -> Result<Vec<crate::ChatSummary>> {
        self.aggregate(limit, None)
    }

    pub(crate) fn aggregate(
        &self,
        limit: usize,
        token: Option<&CancelToken>,
    ) -> Result<Vec<crate::ChatSummary>> {
        if limit == 0 {
            return Ok(Vec::new());
        }
        let check = || {
            if token.is_some_and(CancelToken::is_cancelled) {
                return Err(crate::operation::local_error(
                    sys::WP_ERR_CANCELLED,
                    "cancelled",
                    "Listing cancelled",
                ));
            }
            Ok(())
        };
        let project_limit = if self.client.has_capability(crate::Capability::Projects) {
            limit.max(4)
        } else {
            0
        };
        let mut projects = crate::resources::Pager::new(project_limit);
        while let Some((cursor, size)) = projects.request() {
            check()?;
            let page = self.client.projects().list_projects(cursor, size)?;
            if !projects.push(page.items, page.next_cursor)? {
                break;
            }
        }
        crate::resources::aggregate_chats(limit, projects.items, |scope, cursor, size| {
            check()?;
            match scope {
                Some(project) => self.client.projects().list_chats(project, size, cursor),
                None => self.list_chats(cursor, size),
            }
        })
    }

    pub fn list(&self, limit: usize) -> Result<Vec<crate::ChatSummary>> {
        let mut pager = crate::resources::Pager::new(limit);
        while let Some((cursor, size)) = pager.request() {
            let page = self.list_chats(cursor, size)?;
            if !pager.push(page.items, page.next_cursor)? {
                break;
            }
        }
        Ok(pager.items)
    }

    pub fn send_stream<F>(
        &self,
        prompt: &str,
        options: &ChatSendOptions<'_>,
        on_event: F,
    ) -> Result<TimingSnapshot>
    where
        F: FnMut(StreamEvent) -> bool,
    {
        // No Rust unwind may cross the C callback boundary.
        struct Callback<F> {
            listeners: Vec<crate::operation::Listener>,
            subscriptions: Vec<crate::operation::SdkListener>,
            terminal: Option<OperationState>,
            chat_id: String,
            handler: F,
            panic: Option<Box<dyn std::any::Any + Send>>,
        }
        unsafe extern "C" fn cb<F>(
            ev: *const sys::wp_stream_event_t,
            userdata: *mut c_void,
        ) -> c_int
        where
            F: FnMut(StreamEvent) -> bool,
        {
            let state = &mut *(userdata as *mut Callback<F>);
            let e = &*ev;
            let parsed = StreamEvent {
                kind: StreamEventKind::from_raw(e.kind),
                raw_kind: e.kind,
                operation_state: OperationState::from_raw(e.operation_state),
                raw_operation_state: e.operation_state,
                part_id: view_to_string(e.part_id),
                text: view_to_string(e.text),
                metadata_json: view_to_string(e.metadata_json),
                research_status: ResearchStatus::from_raw(e.research_status),
            };
            if parsed.kind == StreamEventKind::StatusTerminal {
                state.terminal = Some(parsed.operation_state);
            }
            crate::operation::route(&state.listeners, &parsed);
            crate::SdkEvents::stream(&state.subscriptions, &state.chat_id, &parsed);
            match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| (state.handler)(parsed)))
            {
                Ok(keep_going) => i32::from(!keep_going),
                Err(payload) => {
                    state.panic = Some(payload);
                    1
                }
            }
        }

        let mut opts = MaybeUninit::<sys::wp_chat_send_options_t>::zeroed();
        let mut o = unsafe {
            sys::wp_chat_send_options_init(opts.as_mut_ptr());
            opts.assume_init()
        };
        o.prompt = str_view(prompt);
        if let Some(cid) = options.chat_id {
            o.chat_id = str_view(cid);
        }
        if let Some(m) = options.model {
            o.model = str_view(m);
        }
        if let Some(eff) = options.effort {
            o.effort = str_view(eff);
        }
        o.tool = options.tool.to_raw();
        o.tool_timeout_ms = options.tool_timeout_ms;
        o.temporary = u8::from(options.temporary);
        o.cancel_token = options.cancel_token.map_or(null_mut(), |c| c.raw());
        o.action = options.action.to_raw();
        if let Some(mid) = options.target_message_id {
            o.target_message_id = str_view(mid);
        }
        if let Some(pid) = options.project_id {
            o.project_id = str_view(pid);
        }
        let raw_attachments: Vec<sys::wp_attachment_input_t> = options
            .attachments
            .iter()
            .map(|att| sys::wp_attachment_input_t {
                path: str_view(att.path.as_deref().unwrap_or("")),
                name: str_view(att.name.as_deref().unwrap_or("")),
                mime_type: str_view(att.mime_type.as_deref().unwrap_or("")),
                data: att
                    .data
                    .as_ref()
                    .filter(|b| !b.is_empty())
                    .map_or(null(), |b| b.as_ptr()),
                data_len: att.data.as_ref().map_or(0, Vec::len),
            })
            .collect();
        if !raw_attachments.is_empty() {
            o.attachments = raw_attachments.as_ptr();
            o.attachment_count = raw_attachments.len();
        }

        let mut timing = sys::wp_timing_snapshot_t {
            struct_size: std::mem::size_of::<sys::wp_timing_snapshot_t>() as u32,
            ..Default::default()
        };
        let mut err = ErrorGuard::new();
        let events = self.client.events();
        let chat_id = options.chat_id.unwrap_or_default();
        events.publish("chat.send.started", chat_id, None);
        let subscriptions = events.snapshot();
        let mut state = Callback {
            listeners: self.client.routes.listeners(),
            chat_id: if subscriptions.is_empty() { String::new() } else { chat_id.to_owned() },
            subscriptions,
            terminal: None,
            handler: on_event,
            panic: None,
        };
        let rc = unsafe {
            sys::wp_chats_send_stream(
                self.client.raw,
                &o,
                Some(cb::<F>),
                (&mut state as *mut Callback<F>).cast(),
                &mut timing,
                err.as_mut_ptr(),
            )
        };
        let terminal = match rc {
            _ if state.panic.is_some() => "chat.send.failed",
            sys::WP_OK if state.terminal == Some(OperationState::Cancelled) => "chat.send.cancelled",
            sys::WP_OK if state.terminal == Some(OperationState::Failed) => "chat.send.failed",
            sys::WP_OK => "chat.send.completed",
            sys::WP_ERR_CANCELLED => "chat.send.cancelled",
            _ => "chat.send.failed",
        };
        events.publish(terminal, chat_id, None);
        if let Some(payload) = state.panic {
            std::panic::resume_unwind(payload);
        }
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(TimingSnapshot::from(timing))
    }

    pub fn list_page(&self, cursor: Option<&str>, limit: u32) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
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
            sys::wp_chats_get(
                self.client.raw,
                str_view(chat_id),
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
        self.client.events().publish("chat.updated", chat_id, None);
        Ok(())
    }

    pub fn delete(&self, chat_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_chats_delete(self.client.raw, str_view(chat_id), err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.client.events().publish("chat.deleted", chat_id, None);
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
        let raw = owned_str_to_string(out);
        self.client.events().publish("chat.branched", chat_id, crate::resources::history_id(&raw).as_deref());
        Ok(raw)
    }

    pub fn prepare(&self, chat_id: &str) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_prepare(
                self.client.raw,
                str_view(chat_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let raw = owned_str_to_string(out);
        self.client.events().publish("chat.prepared", crate::resources::history_id(&raw).as_deref().unwrap_or(chat_id), None);
        Ok(raw)
    }

    /// Fluent builder for sending, editing, or retrying a message synchronously.
    pub fn send(&self, prompt: impl Into<String>) -> ChatSendBuilder<'a> {
        ChatSendBuilder {
            client: self.client,
            prompt: prompt.into(),
            chat_id: None,
            model: None,
            effort: None,
            tool: ToolKind::None,
            tool_timeout_ms: 0,
            temporary: false,
            cancel_token: None,
            action: MessageAction::Send,
            target_message_id: None,
            project_id: None,
            attachments: Vec::new(),
        }
    }

    /// Return a bound handle for a specific chat ID (`chat.send()`, `chat.rename()`, `chat.delete()`, etc.).
    pub fn chat(&self, chat_id: impl Into<String>) -> ChatHandle<'a> {
        ChatHandle {
            client: self.client,
            chat_id: chat_id.into(),
        }
    }

    pub fn list_chats(&self, cursor: Option<&str>, limit: u32) -> Result<ChatPage> {
        Ok(ChatPage::from_json(self.list_page(cursor, limit)?))
    }

    pub fn move_to_project(&self, chat_id: &str, project_id: Option<&str>) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_move_to_project(
                self.client.raw,
                str_view(chat_id),
                str_view(project_id.unwrap_or("")),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.client.events().publish("chat.moved", chat_id, project_id);
        Ok(())
    }

    pub fn download_resource(
        &self,
        chat_id: &str,
        resource_uri: &str,
    ) -> Result<DownloadedResource> {
        let mut out_bytes = unsafe { MaybeUninit::<sys::wp_owned_bytes_t>::zeroed().assume_init() };
        let mut out_mime = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_chats_download_resource(
                self.client.raw,
                str_view(chat_id),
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
        let bytes = if out_bytes.data.is_null() || out_bytes.len == 0 {
            Vec::new()
        } else {
            unsafe { std::slice::from_raw_parts(out_bytes.data, out_bytes.len) }.to_vec()
        };
        unsafe { sys::wp_owned_bytes_free(&mut out_bytes) };
        let mime_type = owned_str_to_string(out_mime);
        Ok(DownloadedResource { bytes, mime_type })
    }
}

/// Fluent synchronous message builder returned by [`ChatsView::send`].
pub struct ChatSendBuilder<'a> {
    client: &'a Client,
    prompt: String,
    chat_id: Option<String>,
    model: Option<String>,
    effort: Option<String>,
    tool: ToolKind,
    tool_timeout_ms: u32,
    temporary: bool,
    cancel_token: Option<&'a CancelToken>,
    action: MessageAction,
    target_message_id: Option<String>,
    project_id: Option<String>,
    attachments: Vec<AttachmentInput>,
}

impl<'a> ChatSendBuilder<'a> {
    pub fn chat_id(mut self, id: impl Into<String>) -> Self {
        self.chat_id = Some(id.into());
        self
    }

    pub fn model(mut self, model: impl Into<String>) -> Self {
        self.model = Some(model.into());
        self
    }

    pub fn effort(mut self, effort: impl Into<String>) -> Self {
        self.effort = Some(effort.into());
        self
    }

    pub fn tool(mut self, tool: ToolKind) -> Self {
        self.tool = tool;
        self
    }

    pub fn tool_timeout_ms(mut self, timeout_ms: u32) -> Self {
        self.tool_timeout_ms = timeout_ms;
        self
    }

    pub fn temporary(mut self, temporary: bool) -> Self {
        self.temporary = temporary;
        self
    }

    pub fn cancel_token(mut self, token: &'a CancelToken) -> Self {
        self.cancel_token = Some(token);
        self
    }

    pub fn project_id(mut self, project_id: impl Into<String>) -> Self {
        self.project_id = Some(project_id.into());
        self
    }

    pub fn attachment(mut self, attachment: AttachmentInput) -> Self {
        self.attachments.push(attachment);
        self
    }

    pub fn attachments(mut self, attachments: Vec<AttachmentInput>) -> Self {
        self.attachments = attachments;
        self
    }

    pub fn edit(mut self, message_id: impl Into<String>) -> Self {
        self.action = MessageAction::Edit;
        self.target_message_id = Some(message_id.into());
        self
    }

    pub fn retry(mut self, message_id: impl Into<String>) -> Self {
        self.action = MessageAction::Retry;
        self.target_message_id = Some(message_id.into());
        self
    }

    fn options(&self) -> ChatSendOptions<'_> {
        ChatSendOptions {
            chat_id: self.chat_id.as_deref(),
            model: self.model.as_deref(),
            effort: self.effort.as_deref(),
            tool: self.tool,
            tool_timeout_ms: self.tool_timeout_ms,
            temporary: self.temporary,
            cancel_token: self.cancel_token,
            action: self.action,
            target_message_id: self.target_message_id.as_deref(),
            project_id: self.project_id.as_deref(),
            attachments: &self.attachments,
        }
    }

    /// Build a lazy, shareable operation. The first waiter runs the send.
    pub fn operation(mut self) -> Result<crate::MessageOperation<'a>> {
        let prompt = std::mem::take(&mut self.prompt);
        let parent = self.cancel_token.take();
        crate::MessageOperation::with_context(
            crate::OperationContext {
                prompt,
                model: self.model.take(),
                effort: self.effort.take(),
                resource_id: self.chat_id.clone(),
                ..Default::default()
            },
            parent,
            self.client.routes.hooks(),
            Box::new(move |request, token, emit| {
                let opts = ChatSendOptions {
                    model: request.model.as_deref(),
                    effort: request.effort.as_deref(),
                    cancel_token: Some(token),
                    ..self.options()
                };
                self.client
                    .chats()
                    .send_stream(&request.prompt, &opts, emit)
            }),
        )
    }

    /// Execute and collect the full typed [`Response`].
    pub fn collect(self) -> Result<Response> {
        let mut events = Vec::new();
        let timing = self
            .client
            .chats()
            .send_stream(&self.prompt, &self.options(), |ev| {
                events.push(ev);
                true
            })?;
        Ok(Response::from_events(events, Some(timing)))
    }
}

/// Bound synchronous handle for a single chat conversation.
pub struct ChatHandle<'a> {
    client: &'a Client,
    chat_id: String,
}

impl<'a> ChatHandle<'a> {
    pub fn ask(&self, text: impl Into<String>) -> Result<crate::MessageOperation<'a>> {
        self.send(text).operation()
    }

    pub fn id(&self) -> &str {
        &self.chat_id
    }

    pub fn send(&self, prompt: impl Into<String>) -> ChatSendBuilder<'a> {
        self.client.chats().send(prompt).chat_id(self.chat_id.clone())
    }

    pub fn edit(
        &self,
        message_id: impl Into<String>,
        new_prompt: impl Into<String>,
    ) -> ChatSendBuilder<'a> {
        self.send(new_prompt).edit(message_id)
    }

    pub fn retry(&self, message_id: impl Into<String>) -> ChatSendBuilder<'a> {
        self.send("").retry(message_id)
    }

    pub fn prepare(&self) -> Result<String> {
        self.client.chats().prepare(&self.chat_id)
    }

    pub fn get(&self) -> Result<String> {
        self.client.chats().get(&self.chat_id)
    }

    pub fn rename(&self, title: &str) -> Result<()> {
        self.client.chats().rename(&self.chat_id, title)
    }

    pub fn delete(&self) -> Result<()> {
        self.client.chats().delete(&self.chat_id)
    }

    pub fn branch(&self, message_id: &str) -> Result<String> {
        self.client.chats().branch(&self.chat_id, message_id)
    }

    pub fn move_to_project(&self, project_id: Option<&str>) -> Result<()> {
        self.client.chats().move_to_project(&self.chat_id, project_id)
    }

    pub fn download_resource(&self, resource_uri: &str) -> Result<DownloadedResource> {
        self.client
            .chats()
            .download_resource(&self.chat_id, resource_uri)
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

    pub fn catalog(&self, force_refresh: bool) -> Result<ModelCatalog> {
        Ok(ModelCatalog::from_json(self.list(force_refresh)?))
    }
}

impl<'a> ProjectsView<'a> {
    pub fn project(&self, id: impl Into<String>) -> crate::ProjectHandle<'a> {
        crate::ProjectHandle {
            client: self.client,
            id: id.into(),
        }
    }

    pub fn list(&self, limit: usize) -> Result<Vec<crate::ProjectInfo>> {
        let mut pager = crate::resources::Pager::new(limit);
        while let Some((cursor, size)) = pager.request() {
            let page = self.list_projects(cursor, size)?;
            if !pager.push(page.items, page.next_cursor)? {
                break;
            }
        }
        Ok(pager.items)
    }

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

    pub fn list_projects(&self, cursor: Option<&str>, limit: u32) -> Result<ProjectPage> {
        Ok(ProjectPage::from_json(self.list_page(cursor, limit)?))
    }

    pub fn get(&self, project_id: &str) -> Result<ProjectInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_get(
                self.client.raw,
                str_view(project_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(ProjectInfo::from_json(owned_str_to_string(out)))
    }

    pub fn create(&self, name: &str, instructions: &str) -> Result<ProjectInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_create(
                self.client.raw,
                str_view(name),
                str_view(instructions),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let project = ProjectInfo::from_json(owned_str_to_string(out));
        self.client.events().publish("project.created", &project.id, None);
        Ok(project)
    }

    pub fn update(
        &self,
        project_id: &str,
        name: Option<&str>,
        instructions: Option<&str>,
    ) -> Result<ProjectInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_update(
                self.client.raw,
                str_view(project_id),
                str_view(name.unwrap_or("")),
                str_view(instructions.unwrap_or("")),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let project = ProjectInfo::from_json(owned_str_to_string(out));
        self.client.events().publish("project.updated", project_id, None);
        Ok(project)
    }

    pub fn delete(&self, project_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_delete(self.client.raw, str_view(project_id), err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.client.events().publish("project.deleted", project_id, None);
        Ok(())
    }

    pub fn list_attachments(&self, project_id: &str) -> Result<Vec<AttachmentInfo>> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_attachments_list(
                self.client.raw,
                str_view(project_id),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(AttachmentInfo::list_from_json(&owned_str_to_string(out)))
    }

    pub fn upload_attachment(
        &self,
        project_id: &str,
        filename: &str,
        mime_type: &str,
        data: &[u8],
    ) -> Result<AttachmentInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_attachments_upload(
                self.client.raw,
                str_view(project_id),
                str_view(filename),
                str_view(mime_type),
                sys::wp_bytes_view_t {
                    data: if data.is_empty() { null() } else { data.as_ptr() },
                    len: data.len(),
                },
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let file = AttachmentInfo::from_json(owned_str_to_string(out));
        self.client.events().publish("project.attachment.added", project_id, Some(&file.id));
        Ok(file)
    }

    pub fn list_chats(
        &self,
        project_id: &str,
        limit: u32,
        cursor: Option<&str>,
    ) -> Result<ChatPage> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_list_chats(
                self.client.raw,
                str_view(project_id),
                limit,
                str_view(cursor.unwrap_or("")),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(ChatPage::from_json(owned_str_to_string(out)))
    }

    pub fn options(&self) -> Result<ProjectOptions> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_projects_options(self.client.raw, &mut out, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(ProjectOptions::from_json(owned_str_to_string(out)))
    }

    pub fn delete_attachment(&self, project_id: &str, attachment_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_attachments_delete(
                self.client.raw,
                str_view(project_id),
                str_view(attachment_id),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.client.events().publish("project.attachment.removed", project_id, Some(attachment_id));
        Ok(())
    }
}

struct AudioCbState {
    handler: Box<dyn FnMut(TranscriptionEvent) + Send>,
}

unsafe extern "C" fn on_rust_audio_event(
    ev: *const sys::wp_transcription_event_t,
    userdata: *mut c_void,
) {
    if userdata.is_null() || ev.is_null() {
        return;
    }
    let state = &mut *(userdata as *mut AudioCbState);
    let e = &*ev;
    let parsed = TranscriptionEvent {
        kind: TranscriptionEventKind::from_raw(e.kind),
        text: view_to_string(e.text),
        utterance_id: view_to_string(e.utterance_id),
        language: view_to_string(e.language),
        error_message: view_to_string(e.error_message),
        is_final: e.is_final != 0,
    };
    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| (state.handler)(parsed)));
}

fn to_raw_audio_config(cfg: &AudioConfig) -> sys::wp_audio_config_t {
    sys::wp_audio_config_t {
        format: cfg.format.to_raw(),
        sample_rate_hz: cfg.sample_rate_hz,
        channels: cfg.channels,
        bits_per_sample: cfg.bits_per_sample,
        language_hint: str_view(cfg.language_hint.as_deref().unwrap_or("")),
    }
}

pub struct AudioStream {
    raw: *mut sys::wp_audio_stream_t,
    cb_state: *mut AudioCbState,
    finished: bool,
}

unsafe impl Send for AudioStream {}

impl AudioStream {
    pub fn push(&mut self, audio_bytes: &[u8]) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_audio_stream_push(
                self.raw,
                if audio_bytes.is_empty() {
                    null()
                } else {
                    audio_bytes.as_ptr()
                },
                audio_bytes.len(),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn finish(mut self) -> Result<TranscriptionResult> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_audio_stream_finish(self.raw, &mut out, err.as_mut_ptr()) };
        self.finished = true;
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(TranscriptionResult::from_json(owned_str_to_string(out)))
    }

    pub fn cancel(&mut self) -> Result<()> {
        if self.raw.is_null() {
            return Ok(());
        }
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_audio_stream_cancel(self.raw, err.as_mut_ptr()) };
        self.finished = true;
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

impl Drop for AudioStream {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_audio_stream_destroy(self.raw) };
            self.raw = null_mut();
        }
        if !self.cb_state.is_null() {
            unsafe { drop(Box::from_raw(self.cb_state)) };
            self.cb_state = null_mut();
        }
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

    pub fn limits_info(&self) -> Result<AudioLimits> {
        Ok(AudioLimits::from_json(self.limits()?))
    }

    pub fn open_stream<F>(
        &self,
        config: &AudioConfig,
        cancel_token: Option<&CancelToken>,
        on_event: F,
    ) -> Result<AudioStream>
    where
        F: FnMut(TranscriptionEvent) + Send + 'static,
    {
        let raw_cfg = to_raw_audio_config(config);
        let cb_ptr = Box::into_raw(Box::new(AudioCbState {
            handler: Box::new(on_event),
        }));
        let mut raw_stream = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_audio_open_stream(
                self.client.raw,
                &raw_cfg,
                Some(on_rust_audio_event),
                cb_ptr.cast(),
                cancel_token.map_or(null_mut(), |c| c.raw()),
                &mut raw_stream,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { drop(Box::from_raw(cb_ptr)) };
            return Err(err.into_error(rc));
        }
        Ok(AudioStream {
            raw: raw_stream,
            cb_state: cb_ptr,
            finished: false,
        })
    }

    pub fn transcribe(
        &self,
        audio_bytes: &[u8],
        config: &AudioConfig,
        cancel_token: Option<&CancelToken>,
    ) -> Result<TranscriptionResult> {
        let raw_cfg = to_raw_audio_config(config);
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_audio_transcribe(
                self.client.raw,
                if audio_bytes.is_empty() {
                    null()
                } else {
                    audio_bytes.as_ptr()
                },
                audio_bytes.len(),
                &raw_cfg,
                cancel_token.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(TranscriptionResult::from_json(owned_str_to_string(out)))
    }

    pub fn transcribe_stream<F>(
        &self,
        audio_bytes: &[u8],
        config: &AudioConfig,
        cancel_token: Option<&CancelToken>,
        on_event: F,
    ) -> Result<TranscriptionResult>
    where
        F: FnMut(TranscriptionEvent) + Send + 'static,
    {
        let raw_cfg = to_raw_audio_config(config);
        let mut cb_state = AudioCbState {
            handler: Box::new(on_event),
        };
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_audio_transcribe_stream(
                self.client.raw,
                if audio_bytes.is_empty() {
                    null()
                } else {
                    audio_bytes.as_ptr()
                },
                audio_bytes.len(),
                &raw_cfg,
                Some(on_rust_audio_event),
                (&mut cb_state as *mut AudioCbState).cast(),
                cancel_token.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(TranscriptionResult::from_json(owned_str_to_string(out)))
    }
}

impl<'a> ResearchView<'a> {
    pub fn wait(
        &self,
        session: ResearchSession,
        interval: std::time::Duration,
        timeout: std::time::Duration,
        token: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        crate::lifecycle::wait_research(session, interval, timeout, token, |current| {
            self.poll(&current.session_id, Some(&current.conversation_id), token)
        })
    }

    pub fn start(
        &self,
        prompt: &str,
        chat_id: Option<&str>,
        model_id: Option<&str>,
        cancel_token: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_research_start(
                self.client.raw,
                str_view(prompt),
                str_view(chat_id.unwrap_or("")),
                str_view(model_id.unwrap_or("")),
                cancel_token.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(ResearchSession::from_json(owned_str_to_string(out)))
    }

    pub fn approve(
        &self,
        session_id: &str,
        chat_id: Option<&str>,
        cancel_token: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_research_approve(
                self.client.raw,
                str_view(session_id),
                str_view(chat_id.unwrap_or("")),
                cancel_token.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(ResearchSession::from_json(owned_str_to_string(out)))
    }

    pub fn poll(
        &self,
        session_id: &str,
        chat_id: Option<&str>,
        cancel_token: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_research_poll(
                self.client.raw,
                str_view(session_id),
                str_view(chat_id.unwrap_or("")),
                cancel_token.map_or(null_mut(), |c| c.raw()),
                &mut out,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(ResearchSession::from_json(owned_str_to_string(out)))
    }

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

pub struct SentinelRuntime {
    raw: *mut sys::wp_sentinel_runtime_t,
}

unsafe impl Send for SentinelRuntime {}

impl SentinelRuntime {
    pub fn new() -> Result<Self> {
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_sentinel_runtime_create(&mut raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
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
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(owned_str_to_string(out))
    }

    pub fn solve_challenge(
        &self,
        req_json: &str,
        user_agent: &str,
        cached_token: Option<&str>,
    ) -> Result<String> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_sentinel_runtime_solve_challenge(
                self.raw,
                str_view(req_json),
                str_view(user_agent),
                str_view(cached_token.unwrap_or("")),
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

    pub fn clear(&self) -> Result<()> {
        let rc = unsafe { sys::wp_sentinel_runtime_clear(self.raw) };
        if rc != sys::WP_OK {
            let err = ErrorGuard::new();
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

impl Drop for SentinelRuntime {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_sentinel_runtime_destroy(self.raw) };
            self.raw = null_mut();
        }
    }
}

impl Client {
    /// This registry is shared with the async client.
    pub fn events(&self) -> &crate::SdkEvents {
        &self.routes.events
    }

    /// Registers ordered lifecycle hooks for subsequently created message operations.
    pub fn add_hook(&self, hook: impl crate::OperationHook + 'static) -> crate::Subscription {
        self.routes.add_hook(hook)
    }

    /// Receives chat stream events across this client, including async sends.
    pub fn on_event(
        &self,
        listener: impl Fn(&StreamEvent) + Send + Sync + 'static,
    ) -> crate::Subscription {
        self.routes.listen(listener)
    }

    /// One-step constructor using the shared process-wide [`Runtime`].
    pub fn from_cookies<I, K, V>(provider: ProviderType, cookies: I) -> Result<Self>
    where
        I: IntoIterator<Item = (K, V)>,
        K: AsRef<str>,
        V: AsRef<str>,
    {
        Self::from_cookies_with_options(provider, cookies, &ClientOptions::default())
    }

    /// One-step constructor with custom [`ClientOptions`] using the shared [`Runtime`].
    pub fn from_cookies_with_options<I, K, V>(
        provider: ProviderType,
        cookies: I,
        options: &ClientOptions,
    ) -> Result<Self>
    where
        I: IntoIterator<Item = (K, V)>,
        K: AsRef<str>,
        V: AsRef<str>,
    {
        let rt = Runtime::shared()?;
        let acc = Account::from_kv_iter(
            &rt,
            provider,
            cookies,
            &AccountOptions {
                is_active: true,
                ..Default::default()
            },
        )?;
        Self::create_with_options(&rt, &acc, options)
    }

    /// Create a [`Client`] directly from a [`CredentialStore`] entry using the shared [`Runtime`].
    pub fn from_store<S: CredentialStore + ?Sized>(
        store: &S,
        provider: ProviderType,
        id: &str,
    ) -> Result<Self> {
        Self::from_store_with_options(store, provider, id, &ClientOptions::default())
    }

    /// Create a [`Client`] from a [`CredentialStore`] entry with custom [`ClientOptions`].
    pub fn from_store_with_options<S: CredentialStore + ?Sized>(
        store: &S,
        provider: ProviderType,
        id: &str,
        options: &ClientOptions,
    ) -> Result<Self> {
        let rt = Runtime::shared()?;
        let acc = Account::from_store_with_runtime(&rt, store, provider, id)?;
        Self::create_with_options(&rt, &acc, options)
    }

    /// Create a [`Client`] directly from a JSON credential file (`FileCredentialStore`).
    pub fn from_file(path: impl AsRef<Path>, provider: ProviderType, id: &str) -> Result<Self> {
        let store = FileCredentialStore::new(path.as_ref().to_path_buf());
        Self::from_store(&store, provider, id)
    }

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
        if let Some(ms) = options.connect_timeout_ms {
            o.transport.connect_timeout_ms = ms;
        }
        if let Some(ms) = options.read_timeout_ms {
            o.transport.read_timeout_ms = ms;
        }
        if let Some(proxy) = options.proxy_url.as_deref() {
            o.transport.proxy_url = str_view(proxy);
        }
        if let Some(origin) = options.origin_override.as_deref() {
            o.origin_override = str_view(origin);
        }
        let mut raw = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_client_create(runtime.raw(), account.raw(), &o, &mut raw, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            raw,
            routes: Default::default(),
        })
    }

    pub fn open(&mut self) -> Result<()> {
        self.open_shared()
    }

    pub fn verify_account(&self) -> Result<AccountInfo> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_account_verify(self.raw, &mut out, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(AccountInfo {
            raw_json: owned_str_to_string(out),
        })
    }

    pub fn close(&mut self) -> Result<()> {
        self.close_shared()
    }

    pub(crate) fn open_shared(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_client_open(self.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub(crate) fn close_shared(&self) -> Result<()> {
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

    pub fn provider(&self) -> Option<ProviderType> {
        ProviderType::from_raw(unsafe { sys::wp_client_provider(self.raw) })
    }

    pub fn lifecycle_state(&self) -> LifecycleState {
        LifecycleState::from_raw(unsafe { sys::wp_client_lifecycle_state(self.raw) })
    }

    pub fn capability_mask(&self) -> u64 {
        unsafe { sys::wp_client_capabilities(self.raw) }
    }

    pub fn has_capability(&self, cap: Capability) -> bool {
        unsafe { sys::wp_client_has_capability(self.raw, cap as sys::wp_capability_t) != 0 }
    }

    pub fn into_async(self) -> AsyncClient {
        AsyncClient::from_client(self)
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_client_destroy(self.raw) };
        }
    }
}

// SAFETY: `wp_client` synchronizes lifecycle transitions and provider engine access via `mu`,
// per-engine `std::mutex`, `SingleFlight`, `BoundedCache`, and `libcurl` share locks.
unsafe impl Send for Client {}
unsafe impl Sync for Client {}

impl fmt::Debug for Client {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Client")
            .field("provider", &self.provider())
            .field("lifecycle_state", &self.lifecycle_state())
            .finish()
    }
}
