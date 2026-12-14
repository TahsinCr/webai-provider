use std::ffi::{c_int, c_void};
use std::fmt;
use std::mem::MaybeUninit;
use std::ptr::{null, null_mut};
use std::sync::Arc;

use crate::async_client::AsyncClient;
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
