//! Unified asynchronous A2 `AsyncWebAIProvider<P>` SDK backed by C99 `wp_reactor_t`.

use std::ffi::c_void;
use std::marker::PhantomData;
use std::mem::MaybeUninit;
use std::ptr::{null, null_mut};
use std::sync::Arc;

use crate::error::{bytes_view, str_view, ErrorGuard, Result};
use crate::events::EventBus;
use crate::models::{
    inspect_audio, AccountInfo, AttachmentInfo, AudioConfig, AudioFormat, AudioInfo, AudioLimits,
    ChatPage, DownloadedResource, ModelCatalog, ProjectInfo, ProjectOptions, ProjectPage,
    ResearchSession, Response, SendOptions, TranscriptionEvent, TranscriptionResult,
};
use crate::operation::AsyncMessageOperation;
use crate::provider::{
    build_native_audio_config, create_client_inner, parse_native_audio_event, Account, CancelToken,
    ProviderInner, ProviderOptions, Runtime,
};
use crate::providers::{
    ChatGPT, Claude, Gemini, Generic, Grok, ModelSelection, ProviderSpec, SupportsBranch,
    SupportsDeepResearch, SupportsMemoryShare, SupportsMoveToProject, SupportsProjects,
};
use crate::reactor::{submit_audio_stream, submit_bytes, submit_status, submit_str, Reactor};
use crate::sys;
use crate::{Capability, LifecycleState, ProviderType};

/// Unified non-blocking A2 asynchronous provider SDK.
///
/// Uses a single shared C99 [`Reactor`] thread by default (`0` threads per request),
/// or a caller-provided custom [`Reactor`] via [`AsyncWebAIProvider::with_reactor`].
pub struct AsyncWebAIProvider<P: ProviderSpec = Generic> {
    inner: Arc<ProviderInner>,
    reactor: Reactor,
    _marker: PhantomData<P>,
}

impl<P: ProviderSpec> Clone for AsyncWebAIProvider<P> {
    fn clone(&self) -> Self {
        Self {
            inner: Arc::clone(&self.inner),
            reactor: self.reactor.clone(),
            _marker: PhantomData,
        }
    }
}

impl<P: ProviderSpec> AsyncWebAIProvider<P> {
    pub(crate) fn from_inner(inner: Arc<ProviderInner>, reactor: Reactor) -> Self {
        Self {
            inner,
            reactor,
            _marker: PhantomData,
        }
    }

    pub fn create(runtime: &Runtime, account: &Account) -> Result<Self> {
        Self::create_with_options(runtime, account, &ProviderOptions::default())
    }

    pub fn create_with_options(
        runtime: &Runtime,
        account: &Account,
        options: &ProviderOptions,
    ) -> Result<Self> {
        let reactor = Reactor::shared(runtime)?;
        Self::with_reactor(runtime, account, options, reactor)
    }

    pub fn with_reactor(
        runtime: &Runtime,
        account: &Account,
        options: &ProviderOptions,
        reactor: Reactor,
    ) -> Result<Self> {
        let inner = create_client_inner::<P>(runtime, account, options)?;
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_client_attach_reactor(inner.raw, reactor.raw(), err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            inner,
            reactor,
            _marker: PhantomData,
        })
    }

    pub async fn open(&self) -> Result<()> {
        let raw = self.inner.raw;
        let reactor = self.reactor.raw();
        submit_status(|cb, ud, err| unsafe {
            sys::wp_client_open_async(raw, reactor, cb, ud, err)
        })
        .await?;
        self.inner.events.emit("provider.opened", None, None, "{}");
        Ok(())
    }

    pub async fn close(&self) -> Result<()> {
        let raw = self.inner.raw;
        let reactor = self.reactor.raw();
        submit_status(|cb, ud, err| unsafe {
            sys::wp_client_close_async(raw, reactor, cb, ud, err)
        })
        .await?;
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

    pub async fn verify_account(&self) -> Result<AccountInfo> {
        let raw = self.inner.raw;
        let reactor = self.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_account_verify_async(raw, reactor, cb, ud, err)
        })
        .await?;
        Ok(AccountInfo { raw_json: json })
    }

    pub async fn ask(
        &self,
        prompt: &str,
        selection: impl Into<ModelSelection>,
    ) -> Result<Response> {
        let opts = SendOptions::new().model(selection);
        self.chats().send(prompt, &opts).await
    }

    pub async fn ask_default(&self, prompt: &str) -> Result<Response> {
        let opts = SendOptions::new();
        self.chats().send(prompt, &opts).await
    }

    pub fn events(&self) -> &EventBus {
        &self.inner.events
    }

    pub fn reactor(&self) -> &Reactor {
        &self.reactor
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

    pub fn chats(&self) -> AsyncChatsCollection<'_, P> {
        AsyncChatsCollection { provider: self }
    }

    pub fn projects(&self) -> AsyncProjectsCollection<'_, P>
    where
        P: SupportsProjects,
    {
        AsyncProjectsCollection { provider: self }
    }

    pub fn models(&self) -> AsyncModelsCollection<'_> {
        AsyncModelsCollection {
            raw: self.inner.raw,
            reactor: self.reactor.raw(),
            _lifetime: PhantomData,
        }
    }

    pub fn audio(&self) -> AsyncAudio<'_> {
        AsyncAudio {
            raw: self.inner.raw,
            reactor: self.reactor.raw(),
            _lifetime: PhantomData,
        }
    }

    pub fn research(&self) -> AsyncResearch<'_>
    where
        P: SupportsDeepResearch,
    {
        AsyncResearch {
            raw: self.inner.raw,
            reactor: self.reactor.raw(),
            _lifetime: PhantomData,
        }
    }
}

pub struct AsyncChatsCollection<'a, P: ProviderSpec> {
    provider: &'a AsyncWebAIProvider<P>,
}

impl<'a, P: ProviderSpec> AsyncChatsCollection<'a, P> {
    pub async fn list_page(&self, cursor: &str, limit: u32) -> Result<ChatPage> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_chats_list_async(raw, reactor, str_view(cursor), limit, cb, ud, err)
        })
        .await?;
        Ok(ChatPage::from_json(json))
    }

    pub async fn get(&self, chat_id: &str) -> Result<String> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_str(|cb, ud, err| unsafe {
            sys::wp_chats_get_async(raw, reactor, str_view(chat_id), cb, ud, err)
        })
        .await
    }

    pub async fn prepare(&self, chat_id: &str) -> Result<String> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_str(|cb, ud, err| unsafe {
            sys::wp_chats_prepare_async(raw, reactor, str_view(chat_id), cb, ud, err)
        })
        .await
    }

    pub fn operation(&self, prompt: &str, opts: &SendOptions) -> Result<AsyncMessageOperation> {
        AsyncMessageOperation::create(
            self.provider.inner.raw,
            self.provider.reactor.clone(),
            prompt,
            opts,
        )
    }

    pub async fn send(&self, prompt: &str, opts: &SendOptions) -> Result<Response> {
        self.operation(prompt, opts)?.collect().await
    }

    pub fn chat(&self, chat_id: impl Into<String>) -> AsyncChat<'a, P> {
        AsyncChat {
            provider: self.provider,
            id: chat_id.into(),
        }
    }
}

pub struct AsyncChat<'a, P: ProviderSpec> {
    provider: &'a AsyncWebAIProvider<P>,
    id: String,
}

impl<'a, P: ProviderSpec> AsyncChat<'a, P> {
    pub fn id(&self) -> &str {
        &self.id
    }

    pub async fn get(&self) -> Result<String> {
        self.provider.chats().get(&self.id).await
    }

    pub async fn prepare(&self) -> Result<String> {
        self.provider.chats().prepare(&self.id).await
    }

    pub async fn rename(&self, title: &str) -> Result<()> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_status(|cb, ud, err| unsafe {
            sys::wp_chats_rename_async(
                raw,
                reactor,
                str_view(&self.id),
                str_view(title),
                cb,
                ud,
                err,
            )
        })
        .await
    }

    pub async fn delete(&self) -> Result<()> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_status(|cb, ud, err| unsafe {
            sys::wp_chats_delete_async(raw, reactor, str_view(&self.id), cb, ud, err)
        })
        .await
    }

    pub async fn download_resource(&self, resource_uri: &str) -> Result<DownloadedResource> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let (data, mime_type) = submit_bytes(|cb, ud, err| unsafe {
            sys::wp_chats_download_resource_async(
                raw,
                reactor,
                str_view(&self.id),
                str_view(resource_uri),
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(DownloadedResource {
            bytes: data,
            mime_type,
        })
    }

    pub async fn send(&self, prompt: &str, mut opts: SendOptions) -> Result<Response> {
        opts.chat_id = self.id.clone();
        self.provider.chats().send(prompt, &opts).await
    }

    pub async fn ask(&self, prompt: &str) -> Result<Response> {
        self.send(prompt, SendOptions::new()).await
    }

    pub async fn branch(&self, message_id: &str) -> Result<String>
    where
        P: SupportsBranch,
    {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_str(|cb, ud, err| unsafe {
            sys::wp_chats_branch_async(
                raw,
                reactor,
                str_view(&self.id),
                str_view(message_id),
                cb,
                ud,
                err,
            )
        })
        .await
    }

    pub async fn move_to(&self, project_id: Option<&str>) -> Result<()>
    where
        P: SupportsMoveToProject,
    {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_status(|cb, ud, err| unsafe {
            sys::wp_chats_move_to_project_async(
                raw,
                reactor,
                str_view(&self.id),
                str_view(project_id.unwrap_or("")),
                cb,
                ud,
                err,
            )
        })
        .await
    }
}

pub struct AsyncProjectsCollection<'a, P: ProviderSpec> {
    provider: &'a AsyncWebAIProvider<P>,
}

impl<'a, P: ProviderSpec + SupportsProjects> AsyncProjectsCollection<'a, P> {
    pub async fn list_page(&self, cursor: &str, limit: u32) -> Result<ProjectPage> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_list_async(raw, reactor, str_view(cursor), limit, cb, ud, err)
        })
        .await?;
        Ok(ProjectPage::from_json(json))
    }

    pub async fn get(&self, project_id: &str) -> Result<ProjectInfo> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_get_async(raw, reactor, str_view(project_id), cb, ud, err)
        })
        .await?;
        Ok(ProjectInfo::from_json(json))
    }

    pub async fn create(&self, name: &str, instructions: &str) -> Result<ProjectInfo> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_create_async(
                raw,
                reactor,
                str_view(name),
                str_view(instructions),
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(ProjectInfo::from_json(json))
    }

    pub async fn create_with_memory_share(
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
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_create_with_options_async(
                raw,
                reactor,
                str_view(name),
                str_view(instructions),
                &opts,
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(ProjectInfo::from_json(json))
    }

    pub async fn options(&self) -> Result<ProjectOptions> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_options_async(raw, reactor, cb, ud, err)
        })
        .await?;
        Ok(ProjectOptions::from_json(json))
    }

    pub fn project(&self, project_id: impl Into<String>) -> AsyncProject<'a, P> {
        AsyncProject {
            provider: self.provider,
            id: project_id.into(),
        }
    }
}

pub struct AsyncProject<'a, P: ProviderSpec> {
    provider: &'a AsyncWebAIProvider<P>,
    id: String,
}

impl<'a, P: ProviderSpec + SupportsProjects> AsyncProject<'a, P> {
    pub fn id(&self) -> &str {
        &self.id
    }

    pub async fn get(&self) -> Result<ProjectInfo> {
        self.provider.projects().get(&self.id).await
    }

    pub async fn update(&self, name: &str, instructions: &str) -> Result<ProjectInfo> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_update_async(
                raw,
                reactor,
                str_view(&self.id),
                str_view(name),
                str_view(instructions),
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(ProjectInfo::from_json(json))
    }

    pub async fn delete(&self) -> Result<()> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_status(|cb, ud, err| unsafe {
            sys::wp_projects_delete_async(raw, reactor, str_view(&self.id), cb, ud, err)
        })
        .await
    }

    pub async fn list_chats(&self, limit: u32, cursor: &str) -> Result<ChatPage> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_list_chats_async(
                raw,
                reactor,
                str_view(&self.id),
                limit,
                str_view(cursor),
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(ChatPage::from_json(json))
    }

    pub async fn list_attachments(&self) -> Result<Vec<AttachmentInfo>> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_attachments_list_async(raw, reactor, str_view(&self.id), cb, ud, err)
        })
        .await?;
        Ok(AttachmentInfo::list_from_json(&json))
    }

    pub async fn upload_attachment(
        &self,
        filename: &str,
        mime_type: &str,
        data: &[u8],
    ) -> Result<AttachmentInfo> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_projects_attachments_upload_async(
                raw,
                reactor,
                str_view(&self.id),
                str_view(filename),
                str_view(mime_type),
                bytes_view(data),
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(AttachmentInfo::from_json(json))
    }

    pub async fn delete_attachment(&self, attachment_id: &str) -> Result<()> {
        let raw = self.provider.inner.raw;
        let reactor = self.provider.reactor.raw();
        submit_status(|cb, ud, err| unsafe {
            sys::wp_projects_attachments_delete_async(
                raw,
                reactor,
                str_view(&self.id),
                str_view(attachment_id),
                cb,
                ud,
                err,
            )
        })
        .await
    }
}

pub struct AsyncModelsCollection<'a> {
    raw: *mut sys::wp_client_t,
    reactor: *mut sys::wp_reactor_t,
    _lifetime: PhantomData<&'a ()>,
}

impl<'a> AsyncModelsCollection<'a> {
    pub async fn list_json(&self, force_refresh: bool) -> Result<String> {
        let raw = self.raw;
        let reactor = self.reactor;
        submit_str(|cb, ud, err| unsafe {
            sys::wp_models_list_async(raw, reactor, u8::from(force_refresh), cb, ud, err)
        })
        .await
    }

    pub async fn list(&self, force_refresh: bool) -> Result<ModelCatalog> {
        Ok(ModelCatalog::from_json(
            self.list_json(force_refresh).await?,
        ))
    }
}

struct AsyncAudioCallbackBox {
    cb: Box<dyn FnMut(TranscriptionEvent) + Send>,
}

unsafe extern "C" fn async_audio_event_trampoline(
    ev: *const sys::wp_transcription_event_t,
    ud: *mut c_void,
) {
    if ev.is_null() || ud.is_null() {
        return;
    }
    let b = &mut *(ud as *mut AsyncAudioCallbackBox);
    (b.cb)(parse_native_audio_event(ev));
}

pub struct AsyncAudioStream {
    raw: *mut sys::wp_audio_stream_t,
    reactor: *mut sys::wp_reactor_t,
    _cb: Option<Box<AsyncAudioCallbackBox>>,
}

unsafe impl Send for AsyncAudioStream {}
unsafe impl Sync for AsyncAudioStream {}

impl Drop for AsyncAudioStream {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_audio_stream_destroy(self.raw) };
            self.raw = null_mut();
        }
    }
}

impl AsyncAudioStream {
    pub async fn push(&self, audio_bytes: &[u8]) -> Result<()> {
        let raw = self.raw;
        let reactor = self.reactor;
        let ptr = if audio_bytes.is_empty() {
            null()
        } else {
            audio_bytes.as_ptr()
        };
        submit_status(|cb, ud, err| unsafe {
            sys::wp_audio_stream_push_async(raw, reactor, ptr, audio_bytes.len(), cb, ud, err)
        })
        .await
    }

    pub async fn finish(&self) -> Result<TranscriptionResult> {
        let raw = self.raw;
        let reactor = self.reactor;
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_audio_stream_finish_async(raw, reactor, cb, ud, err)
        })
        .await?;
        Ok(TranscriptionResult::from_json(json))
    }

    pub async fn cancel(&self) -> Result<()> {
        let raw = self.raw;
        let reactor = self.reactor;
        submit_status(|cb, ud, err| unsafe {
            sys::wp_audio_stream_cancel_async(raw, reactor, cb, ud, err)
        })
        .await
    }
}

pub struct AsyncAudio<'a> {
    raw: *mut sys::wp_client_t,
    reactor: *mut sys::wp_reactor_t,
    _lifetime: PhantomData<&'a ()>,
}

impl<'a> AsyncAudio<'a> {
    pub fn limits(&self) -> Result<AudioLimits> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_audio_limits(self.raw, &mut out, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(AudioLimits::from_json(crate::error::owned_str_to_string(
            out,
        )))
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
            std::ptr::null()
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
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        Ok(crate::models::parse_audio_info_json(
            &crate::error::owned_str_to_string(out),
            bytes.len(),
        ))
    }

    pub async fn transcribe(
        &self,
        audio_bytes: &[u8],
        config: &AudioConfig,
        cancel: Option<&CancelToken>,
    ) -> Result<TranscriptionResult> {
        let cfg = build_native_audio_config(config);
        let raw = self.raw;
        let reactor = self.reactor;
        let ptr = if audio_bytes.is_empty() {
            null()
        } else {
            audio_bytes.as_ptr()
        };
        let ctok = cancel.map_or(null_mut(), |c| c.raw());
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_audio_transcribe_async(
                raw,
                reactor,
                ptr,
                audio_bytes.len(),
                &cfg,
                ctok,
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(TranscriptionResult::from_json(json))
    }

    pub async fn open_stream<F>(
        &self,
        config: &AudioConfig,
        on_event: F,
        cancel: Option<&CancelToken>,
    ) -> Result<AsyncAudioStream>
    where
        F: FnMut(TranscriptionEvent) + Send + 'static,
    {
        let cfg = build_native_audio_config(config);
        let mut cb_box = Box::new(AsyncAudioCallbackBox {
            cb: Box::new(on_event),
        });
        let ud = (&mut *cb_box) as *mut AsyncAudioCallbackBox as *mut c_void;
        let raw = self.raw;
        let reactor = self.reactor;
        let ctok = cancel.map_or(null_mut(), |c| c.raw());
        let ptr = submit_audio_stream(|cb, cb_ud, err| unsafe {
            sys::wp_audio_open_stream_async(
                raw,
                reactor,
                &cfg,
                Some(async_audio_event_trampoline),
                ud,
                ctok,
                cb,
                cb_ud,
                err,
            )
        })
        .await?;
        Ok(AsyncAudioStream {
            raw: ptr.0,
            reactor,
            _cb: Some(cb_box),
        })
    }
}

pub struct AsyncResearch<'a> {
    raw: *mut sys::wp_client_t,
    reactor: *mut sys::wp_reactor_t,
    _lifetime: PhantomData<&'a ()>,
}

impl<'a> AsyncResearch<'a> {
    pub async fn start(
        &self,
        prompt: &str,
        chat_id: &str,
        model_id: &str,
        cancel: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let raw = self.raw;
        let reactor = self.reactor;
        let ctok = cancel.map_or(null_mut(), |c| c.raw());
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_research_start_async(
                raw,
                reactor,
                str_view(prompt),
                str_view(chat_id),
                str_view(model_id),
                ctok,
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(ResearchSession::from_json(json))
    }

    pub async fn approve(
        &self,
        session_id: &str,
        chat_id: &str,
        cancel: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let raw = self.raw;
        let reactor = self.reactor;
        let ctok = cancel.map_or(null_mut(), |c| c.raw());
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_research_approve_async(
                raw,
                reactor,
                str_view(session_id),
                str_view(chat_id),
                ctok,
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(ResearchSession::from_json(json))
    }

    pub async fn poll(
        &self,
        session_id: &str,
        chat_id: &str,
        cancel: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let raw = self.raw;
        let reactor = self.reactor;
        let ctok = cancel.map_or(null_mut(), |c| c.raw());
        let json = submit_str(|cb, ud, err| unsafe {
            sys::wp_research_poll_async(
                raw,
                reactor,
                str_view(session_id),
                str_view(chat_id),
                ctok,
                cb,
                ud,
                err,
            )
        })
        .await?;
        Ok(ResearchSession::from_json(json))
    }

    pub async fn cancel(&self, session_id: &str) -> Result<()> {
        let raw = self.raw;
        let reactor = self.reactor;
        submit_status(|cb, ud, err| unsafe {
            sys::wp_research_cancel_async(raw, reactor, str_view(session_id), cb, ud, err)
        })
        .await
    }
}

pub type AsyncChatGPTWebAIProvider = AsyncWebAIProvider<ChatGPT>;
pub type AsyncClaudeWebAIProvider = AsyncWebAIProvider<Claude>;
pub type AsyncGeminiWebAIProvider = AsyncWebAIProvider<Gemini>;
pub type AsyncGrokWebAIProvider = AsyncWebAIProvider<Grok>;
