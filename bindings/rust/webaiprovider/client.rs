use std::ffi::{c_int, c_void};
use std::fmt;
use std::mem::MaybeUninit;
use std::ptr::{null, null_mut};
use std::sync::{Arc, OnceLock};

use crate::async_client::AsyncClient;
use crate::models::{
    AttachmentInfo, AudioLimits, ChatPage, DownloadedResource, MessageAction, ModelCatalog,
    ProjectInfo, ProjectPage, Response,
};
use crate::sys;

use crate::error::{owned_str_to_string, str_view, view_to_string, ErrorGuard, Result};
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
    pub temporary: bool,
    pub cancel_token: Option<&'a CancelToken>,
    pub action: MessageAction,
    pub target_message_id: Option<&'a str>,
}

pub struct Client {
    pub(crate) raw: *mut sys::wp_client_t,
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
        options: &ChatSendOptions<'_>,
        on_event: F,
    ) -> Result<TimingSnapshot>
    where
        F: FnMut(StreamEvent) -> bool,
    {
        // No Rust unwind may cross the C callback boundary.
        struct Callback<F> {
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
        o.temporary = u8::from(options.temporary);
        o.cancel_token = options.cancel_token.map_or(null_mut(), |c| c.raw());
        o.action = options.action.to_raw();
        if let Some(mid) = options.target_message_id {
            o.target_message_id = str_view(mid);
        }

        let mut timing = sys::wp_timing_snapshot_t {
            struct_size: std::mem::size_of::<sys::wp_timing_snapshot_t>() as u32,
            ..Default::default()
        };
        let mut err = ErrorGuard::new();
        let mut state = Callback {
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
        Ok(())
    }

    pub fn delete(&self, chat_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_chats_delete(self.client.raw, str_view(chat_id), err.as_mut_ptr()) };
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

    /// Fluent builder for sending, editing, or retrying a message synchronously.
    pub fn send(&self, prompt: impl Into<String>) -> ChatSendBuilder<'a> {
        ChatSendBuilder {
            client: self.client,
            prompt: prompt.into(),
            chat_id: None,
            model: None,
            effort: None,
            tool: ToolKind::None,
            temporary: false,
            cancel_token: None,
            action: MessageAction::Send,
            target_message_id: None,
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
    temporary: bool,
    cancel_token: Option<&'a CancelToken>,
    action: MessageAction,
    target_message_id: Option<String>,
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

    pub fn temporary(mut self, temporary: bool) -> Self {
        self.temporary = temporary;
        self
    }

    pub fn cancel_token(mut self, token: &'a CancelToken) -> Self {
        self.cancel_token = Some(token);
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

    /// Execute and collect the full typed [`Response`].
    pub fn collect(self) -> Result<Response> {
        let mut events = Vec::new();
        let opts = ChatSendOptions {
            chat_id: self.chat_id.as_deref(),
            model: self.model.as_deref(),
            effort: self.effort.as_deref(),
            tool: self.tool,
            temporary: self.temporary,
            cancel_token: self.cancel_token,
            action: self.action,
            target_message_id: self.target_message_id.as_deref(),
        };
        let timing = self.client.chats().send_stream(&self.prompt, &opts, |ev| {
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
        Ok(ProjectInfo::from_json(owned_str_to_string(out)))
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
        Ok(ProjectInfo::from_json(owned_str_to_string(out)))
    }

    pub fn delete(&self, project_id: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_projects_delete(self.client.raw, str_view(project_id), err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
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
        Ok(AttachmentInfo::from_json(owned_str_to_string(out)))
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
        Ok(())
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
        let owned: Vec<(String, String)> = cookies
            .into_iter()
            .map(|(k, v)| (k.as_ref().to_owned(), v.as_ref().to_owned()))
            .collect();
        let pairs: Vec<(&str, &str)> = owned
            .iter()
            .map(|(k, v)| (k.as_str(), v.as_str()))
            .collect();
        let acc = Account::from_cookies(&rt, provider, &pairs)?;
        Self::create_with_options(&rt, &acc, options)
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
        Ok(Self { raw })
    }

    pub fn open(&mut self) -> Result<()> {
        self.open_shared()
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
