use std::collections::VecDeque;
use std::future::{poll_fn, Future};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::pin::Pin;
use std::sync::{Arc, Condvar, Mutex, OnceLock};
use std::task::{Context, Poll, Waker};
use std::thread;
use std::time::Duration;

use crate::client::{
    Account, AudioStream, CancelToken, ChatSendOptions, Client, ClientOptions, Runtime,
};
use crate::error::{ErrorKind, Result, WebAIError};
use crate::models::{
    AccountInfo, AttachmentInfo, AttachmentInput, AudioConfig, AudioLimits, ChatPage,
    DownloadedResource, MessageAction, ModelCatalog, ProjectInfo, ProjectOptions, ProjectPage,
    ResearchSession, Response, TranscriptionEvent, TranscriptionResult,
};
use crate::stream::{StreamEvent, StreamEventKind, TimingSnapshot, ToolKind};
use crate::{sys, Capability, LifecycleState, ProviderType};

const POOL_MIN_WORKERS: usize = 4;
const POOL_IDLE_TIMEOUT: Duration = Duration::from_secs(30);

type Job = Box<dyn FnOnce() + Send + 'static>;

struct PoolState {
    queue: VecDeque<Job>,
    total_workers: usize,
    idle_workers: usize,
}

struct ElasticPool {
    state: Mutex<PoolState>,
    cv: Condvar,
}

impl ElasticPool {
    fn global() -> &'static Self {
        static POOL: OnceLock<ElasticPool> = OnceLock::new();
        POOL.get_or_init(|| Self {
            state: Mutex::new(PoolState {
                queue: VecDeque::new(),
                total_workers: 0,
                idle_workers: 0,
            }),
            cv: Condvar::new(),
        })
    }

    fn spawn(&self, job: Job) -> std::result::Result<(), String> {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if st.idle_workers > st.queue.len() {
            st.queue.push_back(job);
            self.cv.notify_one();
            return Ok(());
        }
        // Always spawn on demand if all existing workers are busy so long RPCs never starve short ones.
        st.total_workers += 1;
        drop(st);

        let spawn_res = thread::Builder::new()
            .name("wp-async-worker".to_string())
            .spawn(move || {
                job();
                ElasticPool::global().worker_loop();
            });

        if let Err(err) = spawn_res {
            let mut st = self
                .state
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            st.total_workers = st.total_workers.saturating_sub(1);
            return Err(err.to_string());
        }
        Ok(())
    }

    fn worker_loop(&self) {
        let mut st = self
            .state
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        loop {
            while let Some(job) = st.queue.pop_front() {
                drop(st);
                job();
                st = self
                    .state
                    .lock()
                    .unwrap_or_else(|poisoned| poisoned.into_inner());
            }
            st.idle_workers += 1;
            let (guard, timeout_res) = self
                .cv
                .wait_timeout_while(st, POOL_IDLE_TIMEOUT, |s| s.queue.is_empty())
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            st = guard;
            st.idle_workers = st.idle_workers.saturating_sub(1);
            if st.queue.is_empty() && timeout_res.timed_out() && st.total_workers > POOL_MIN_WORKERS
            {
                st.total_workers = st.total_workers.saturating_sub(1);
                return;
            }
        }
    }
}

struct BlockingSlot<T> {
    output: Option<Result<T>>,
    waker: Option<Waker>,
}

struct BlockingState<T> {
    slot: Mutex<BlockingSlot<T>>,
    cancel_on_drop: Option<CancelToken>,
}

/// Runtime-agnostic [`Future`] driven by standard library [`Waker`] notifications.
struct BlockingFuture<T> {
    state: Arc<BlockingState<T>>,
    completed: bool,
}

impl<T> Future for BlockingFuture<T> {
    type Output = Result<T>;

    fn poll(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
        let out = {
            let mut slot = self
                .state
                .slot
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            if let Some(res) = slot.output.take() {
                Some(res)
            } else {
                slot.waker = Some(cx.waker().clone());
                None
            }
        };
        if let Some(res) = out {
            self.completed = true;
            return Poll::Ready(res);
        }
        Poll::Pending
    }
}

impl<T> Drop for BlockingFuture<T> {
    fn drop(&mut self) {
        if !self.completed {
            if let Some(token) = &self.state.cancel_on_drop {
                token.cancel();
            }
        }
    }
}

pub(crate) fn dispatch_message(job: Box<dyn FnOnce() + Send + 'static>) -> Result<()> {
    ElasticPool::global().spawn(job).map_err(spawn_error)
}

fn spawn_error(message: impl Into<String>) -> WebAIError {
    WebAIError {
        status: sys::WP_ERR_PROVIDER,
        kind: ErrorKind::Provider,
        code: "provider_error".to_string(),
        provider: String::new(),
        http_status: 0,
        retry_after_ms: None,
        message_submitted: None,
        capability: 0,
        fatal: true,
        message: message.into(),
    }
}

/// Execute blocking native work on the elastic background worker pool and return a
/// runtime-agnostic [`Future`] compatible with any executor (`tokio`, `smol`,
/// `async-std`, `futures`, `tauri`, GUI loops, etc.) with zero external runtime
/// dependencies.
///
/// If `cancel_on_drop` is provided and the returned future is dropped before
/// completion, [`CancelToken::cancel`] is triggered automatically so `libcurl`
/// wakes and aborts immediately via `curl_multi_wakeup()`.
pub fn spawn_c_task<T, F>(
    cancel_on_drop: Option<CancelToken>,
    work: F,
) -> impl Future<Output = Result<T>> + Send + 'static
where
    T: Send + 'static,
    F: FnOnce() -> Result<T> + Send + 'static,
{
    let state = Arc::new(BlockingState {
        slot: Mutex::new(BlockingSlot {
            output: None,
            waker: None,
        }),
        cancel_on_drop,
    });

    let worker_state = Arc::clone(&state);
    let spawn_res = ElasticPool::global().spawn(Box::new(move || {
        let outcome = match catch_unwind(AssertUnwindSafe(work)) {
            Ok(res) => res,
            Err(_) => Err(spawn_error("Async worker thread panicked")),
        };
        let waker = {
            let mut slot = worker_state
                .slot
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            slot.output = Some(outcome);
            slot.waker.take()
        };
        if let Some(w) = waker {
            w.wake();
        }
    }));

    if let Err(io_err) = spawn_res {
        let mut slot = state
            .slot
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        slot.output = Some(Err(spawn_error(format!(
            "Failed to dispatch async worker task: {io_err}"
        ))));
    }

    BlockingFuture {
        state,
        completed: false,
    }
}

/// Owned send options for `'static` async streaming across executors.
#[derive(Debug, Clone, Default)]
pub struct AsyncChatSendOptions {
    pub chat_id: Option<String>,
    pub model: Option<String>,
    pub effort: Option<String>,
    pub tool: ToolKind,
    pub tool_timeout_ms: u32,
    pub temporary: bool,
    pub cancel_token: Option<CancelToken>,
    pub action: MessageAction,
    pub target_message_id: Option<String>,
    pub project_id: Option<String>,
    pub attachments: Vec<AttachmentInput>,
}

impl AsyncChatSendOptions {
    fn stream_token(&self) -> Result<CancelToken> {
        self.cancel_token
            .as_ref()
            .map_or_else(CancelToken::new, CancelToken::child)
    }

    fn borrowed<'a>(&'a self, token: &'a CancelToken) -> ChatSendOptions<'a> {
        ChatSendOptions {
            chat_id: self.chat_id.as_deref(),
            model: self.model.as_deref(),
            effort: self.effort.as_deref(),
            tool: self.tool,
            tool_timeout_ms: self.tool_timeout_ms,
            temporary: self.temporary,
            cancel_token: Some(token),
            action: self.action,
            target_message_id: self.target_message_id.as_deref(),
            project_id: self.project_id.as_deref(),
            attachments: &self.attachments,
        }
    }
}

impl From<&ChatSendOptions<'_>> for AsyncChatSendOptions {
    fn from(opts: &ChatSendOptions<'_>) -> Self {
        Self {
            chat_id: opts.chat_id.map(str::to_owned),
            model: opts.model.map(str::to_owned),
            effort: opts.effort.map(str::to_owned),
            tool: opts.tool,
            tool_timeout_ms: opts.tool_timeout_ms,
            temporary: opts.temporary,
            cancel_token: opts.cancel_token.cloned(),
            action: opts.action,
            target_message_id: opts.target_message_id.map(str::to_owned),
            project_id: opts.project_id.map(str::to_owned),
            attachments: opts.attachments.to_vec(),
        }
    }
}

impl From<ChatSendOptions<'_>> for AsyncChatSendOptions {
    fn from(opts: ChatSendOptions<'_>) -> Self {
        Self::from(&opts)
    }
}

struct StreamShared {
    events: VecDeque<StreamEvent>,
    terminal: Option<Result<TimingSnapshot>>,
    aborted: bool,
    waker: Option<Waker>,
}

/// Runtime-agnostic incremental stream returned by [`AsyncChatsView::stream`].
///
/// Consume events asynchronously via [`ChatStream::next`] in any executor
/// (`tokio`, `smol`, `async-std`, `futures`, `tauri`, etc.), collect output via
/// [`ChatStream::collect_text`], drain via [`ChatStream::finish`], or poll
/// without blocking via [`ChatStream::try_next`]. Dropping `ChatStream` early
/// cancels the active transfer via [`CancelToken::cancel`].
pub struct ChatStream {
    shared: Arc<Mutex<StreamShared>>,
    space: Option<Arc<Condvar>>,
    cancel_token: Option<CancelToken>,
    timing: Option<TimingSnapshot>,
    finished: bool,
}

impl ChatStream {
    fn start(
        client: Arc<Client>,
        prompt: String,
        options: AsyncChatSendOptions,
        capacity: Option<std::num::NonZeroUsize>,
    ) -> Self {
        Self::from_sender(options.stream_token(), capacity, move |token, emit| {
            client
                .chats()
                .send_stream(&prompt, &options.borrowed(token), emit)
        })
    }

    pub(crate) fn from_sender(
        worker_cancel: Result<CancelToken>,
        capacity: Option<std::num::NonZeroUsize>,
        sender: impl FnOnce(&CancelToken, &mut dyn FnMut(StreamEvent) -> bool) -> Result<TimingSnapshot>
            + Send
            + 'static,
    ) -> Self {
        let space = capacity.map(|_| Arc::new(Condvar::new()));
        let worker_space = space.clone();
        let cancel_token = worker_cancel.as_ref().ok().cloned();
        let shared = Arc::new(Mutex::new(StreamShared {
            events: VecDeque::new(),
            terminal: None,
            aborted: false,
            waker: None,
        }));

        let worker_shared = Arc::clone(&shared);

        let spawn_res = ElasticPool::global().spawn(Box::new(move || {
            let outcome = catch_unwind(AssertUnwindSafe(|| {
                let token = worker_cancel?;
                let result = sender(&token, &mut |ev| {
                    let (should_continue, waker) = {
                        let mut st = worker_shared
                            .lock()
                            .unwrap_or_else(|poisoned| poisoned.into_inner());
                        if let (Some(space), Some(cap)) = (&worker_space, capacity) {
                            // Parent tokens have no Rust notification callback. Recheck
                            // periodically as well as on every pop and explicit cancel.
                            while st.events.len() >= cap.get()
                                && !st.aborted
                                && !token.is_cancelled()
                            {
                                st = space
                                    .wait_timeout(st, Duration::from_millis(25))
                                    .unwrap_or_else(|p| p.into_inner())
                                    .0;
                            }
                            if token.is_cancelled() {
                                return false;
                            }
                        }
                        if st.aborted {
                            (false, st.waker.take())
                        } else {
                            st.events.push_back(ev);
                            (true, st.waker.take())
                        }
                    };
                    if let Some(w) = waker {
                        w.wake();
                    }
                    should_continue
                });
                if capacity.is_some() && result.is_ok() && token.is_cancelled() {
                    return Err(crate::operation::local_error(
                        sys::WP_ERR_CANCELLED,
                        "cancelled",
                        "Stream cancelled",
                    ));
                }
                result
            }));

            let terminal = match outcome {
                Ok(res) => res,
                Err(_) => Err(spawn_error("Async stream worker thread panicked")),
            };
            let waker = {
                let mut st = worker_shared
                    .lock()
                    .unwrap_or_else(|poisoned| poisoned.into_inner());
                st.terminal = Some(terminal);
                st.waker.take()
            };
            if let Some(w) = waker {
                w.wake();
            }
        }));

        if let Err(io_err) = spawn_res {
            let mut st = shared
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            st.terminal = Some(Err(spawn_error(format!(
                "Failed to spawn async stream worker: {io_err}"
            ))));
        }

        Self {
            shared,
            space,
            cancel_token,
            timing: None,
            finished: false,
        }
    }

    /// Wait for the next stream event (`None` once the transfer completes).
    pub async fn next(&mut self) -> Option<Result<StreamEvent>> {
        poll_fn(|cx| self.poll_next(Some(cx.waker()))).await
    }

    /// Drain remaining events until completion and return final timing metrics (if completed).
    pub async fn finish(&mut self) -> Result<Option<TimingSnapshot>> {
        while let Some(item) = self.next().await {
            item?;
        }
        Ok(self.timing)
    }

    /// Drain stream events and assemble visible output text (`OutputDelta` / `OutputReplace`).
    pub async fn collect_text(&mut self) -> Result<String> {
        let mut parts = crate::models::TextParts::default();
        while let Some(item) = self.next().await {
            let ev = item?;
            if matches!(
                ev.kind,
                StreamEventKind::OutputBegin
                    | StreamEventKind::OutputDelta
                    | StreamEventKind::OutputReplace
                    | StreamEventKind::OutputEnd
            ) {
                parts.record(&ev);
            }
        }
        Ok(parts.finish())
    }

    /// Drain all events and assemble a rich [`Response`] (`text`, `thinking`, `sources`, `artifacts`, `timing`).
    pub async fn collect_response(&mut self) -> Result<Response> {
        let mut events = Vec::new();
        while let Some(item) = self.next().await {
            events.push(item?);
        }
        Ok(Response::from_events(events, self.timing))
    }

    /// Number of unread events at this instant.
    pub fn buffered_len(&self) -> usize {
        self.shared
            .lock()
            .unwrap_or_else(|p| p.into_inner())
            .events
            .len()
    }

    /// Non-blocking poll for synchronous UI loops.
    pub fn try_next(&mut self) -> Option<Result<StreamEvent>> {
        match self.poll_next(None) {
            Poll::Ready(item) => item,
            Poll::Pending => None,
        }
    }

    fn poll_next(&mut self, waker: Option<&Waker>) -> Poll<Option<Result<StreamEvent>>> {
        if self.finished {
            return Poll::Ready(None);
        }
        let mut st = self.shared.lock().unwrap_or_else(|p| p.into_inner());
        if let Some(event) = st.events.pop_front() {
            if let Some(space) = &self.space {
                space.notify_one();
            }
            return Poll::Ready(Some(Ok(event)));
        }
        let Some(result) = st.terminal.take() else {
            st.waker = waker.cloned();
            return Poll::Pending;
        };
        drop(st);
        self.finished = true;
        self.cancel_token = None;
        match result {
            Ok(timing) => {
                self.timing = Some(timing);
                Poll::Ready(None)
            }
            Err(error) => Poll::Ready(Some(Err(error))),
        }
    }

    /// Cooperatively cancel this stream (`curl_multi_wakeup()`).
    pub fn cancel(&self) {
        let waker = {
            let mut st = self
                .shared
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            st.aborted = true;
            st.waker.take()
        };
        if let Some(space) = &self.space {
            space.notify_all();
        }
        if let Some(tok) = &self.cancel_token {
            tok.cancel();
        }
        if let Some(w) = waker {
            w.wake();
        }
    }

    /// Final native transport timing metrics once the stream ends cleanly.
    pub fn timing(&self) -> Option<TimingSnapshot> {
        self.timing
    }
}

impl Drop for ChatStream {
    fn drop(&mut self) {
        if !self.finished {
            self.cancel();
        }
    }
}

/// Thread-safe, cloneable, runtime-agnostic asynchronous client.
#[derive(Debug, Clone)]
pub struct AsyncClient {
    inner: Arc<Client>,
}

pub struct AsyncChatsView<'a> {
    client: &'a Arc<Client>,
}

pub struct AsyncModelsView<'a> {
    client: &'a Arc<Client>,
}

pub struct AsyncProjectsView<'a> {
    client: &'a Arc<Client>,
}

pub struct AsyncAudioView<'a> {
    client: &'a Arc<Client>,
}

pub struct AsyncResearchView<'a> {
    client: &'a Arc<Client>,
}

impl AsyncClient {
    pub fn create(runtime: &Runtime, account: &Account) -> Result<Self> {
        Ok(Self::from_client(Client::create(runtime, account)?))
    }

    pub fn create_with_options(
        runtime: &Runtime,
        account: &Account,
        options: &ClientOptions,
    ) -> Result<Self> {
        Ok(Self::from_client(Client::create_with_options(
            runtime, account, options,
        )?))
    }

    pub fn from_client(client: Client) -> Self {
        Self {
            inner: Arc::new(client),
        }
    }

    /// One-step async client constructor using the shared process-wide [`Runtime`].
    pub fn from_cookies<I, K, V>(provider: ProviderType, cookies: I) -> Result<Self>
    where
        I: IntoIterator<Item = (K, V)>,
        K: AsRef<str>,
        V: AsRef<str>,
    {
        Ok(Client::from_cookies(provider, cookies)?.into_async())
    }

    /// One-step async client constructor with custom [`ClientOptions`].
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
        Ok(Client::from_cookies_with_options(provider, cookies, options)?.into_async())
    }

    /// Create an [`AsyncClient`] directly from a [`crate::CredentialStore`] entry.
    pub fn from_store<S: crate::CredentialStore + ?Sized>(
        store: &S,
        provider: ProviderType,
        id: &str,
    ) -> Result<Self> {
        Ok(Client::from_store(store, provider, id)?.into_async())
    }

    /// Create an [`AsyncClient`] from a [`crate::CredentialStore`] entry with custom options.
    pub fn from_store_with_options<S: crate::CredentialStore + ?Sized>(
        store: &S,
        provider: ProviderType,
        id: &str,
        options: &ClientOptions,
    ) -> Result<Self> {
        Ok(Client::from_store_with_options(store, provider, id, options)?.into_async())
    }

    /// Create an [`AsyncClient`] directly from a JSON credential file (`FileCredentialStore`).
    pub fn from_file(
        path: impl AsRef<std::path::Path>,
        provider: ProviderType,
        id: &str,
    ) -> Result<Self> {
        Ok(Client::from_file(path, provider, id)?.into_async())
    }

    pub fn from_shared(client: Arc<Client>) -> Self {
        Self { inner: client }
    }

    pub fn events(&self) -> &crate::SdkEvents {
        self.inner.events()
    }

    pub fn sync_client(&self) -> &Arc<Client> {
        &self.inner
    }

    /// Unwrap back into a synchronous [`Client`] when no other clones remain.
    pub fn into_sync(self) -> std::result::Result<Client, Self> {
        Arc::try_unwrap(self.inner).map_err(|inner| Self { inner })
    }

    pub fn open(&self) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(&self.inner);
        spawn_c_task(None, move || client.open_shared())
    }

    pub fn verify_account(&self) -> impl Future<Output = Result<AccountInfo>> + Send + 'static {
        let client = Arc::clone(&self.inner);
        spawn_c_task(None, move || client.verify_account())
    }

    pub fn close(&self) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(&self.inner);
        spawn_c_task(None, move || client.close_shared())
    }

    pub fn chats(&self) -> AsyncChatsView<'_> {
        AsyncChatsView {
            client: &self.inner,
        }
    }

    pub fn models(&self) -> AsyncModelsView<'_> {
        AsyncModelsView {
            client: &self.inner,
        }
    }

    pub fn projects(&self) -> AsyncProjectsView<'_> {
        AsyncProjectsView {
            client: &self.inner,
        }
    }

    pub fn audio(&self) -> AsyncAudioView<'_> {
        AsyncAudioView {
            client: &self.inner,
        }
    }

    pub fn research(&self) -> AsyncResearchView<'_> {
        AsyncResearchView {
            client: &self.inner,
        }
    }

    pub fn provider(&self) -> Option<ProviderType> {
        self.inner.provider()
    }

    pub fn lifecycle_state(&self) -> LifecycleState {
        self.inner.lifecycle_state()
    }

    pub fn capability_mask(&self) -> u64 {
        self.inner.capability_mask()
    }

    pub fn has_capability(&self, cap: Capability) -> bool {
        self.inner.has_capability(cap)
    }
}

impl AsyncChatsView<'_> {
    pub fn ask(&self, text: impl Into<String>) -> Result<crate::AsyncMessageOperation> {
        self.send(text).operation()
    }

    /// Drop the future to stop requesting additional pages.
    pub async fn list_with_projects(&self, limit: usize) -> Result<Vec<crate::ChatSummary>> {
        let token = CancelToken::new()?;
        let client = Arc::clone(self.client);
        spawn_c_task(Some(token.clone()), move || {
            client.chats().aggregate(limit, Some(&token))
        })
        .await
    }

    pub async fn list(&self, limit: usize) -> Result<Vec<crate::ChatSummary>> {
        let mut pager = crate::resources::Pager::new(limit);
        while let Some((cursor, size)) = pager.request() {
            let page = self.list_chats(cursor, size).await?;
            if !pager.push(page.items, page.next_cursor)? {
                break;
            }
        }
        Ok(pager.items)
    }

    /// Start an asynchronous, runtime-agnostic incremental stream immediately.
    pub fn stream(&self, prompt: impl Into<String>, options: &AsyncChatSendOptions) -> ChatStream {
        ChatStream::start(
            Arc::clone(self.client),
            prompt.into(),
            options.clone(),
            None,
        )
    }

    /// Backpressure the native worker when the unread event count reaches capacity.
    pub fn stream_bounded(
        &self,
        prompt: impl Into<String>,
        options: &AsyncChatSendOptions,
        capacity: std::num::NonZeroUsize,
    ) -> ChatStream {
        ChatStream::start(
            Arc::clone(self.client),
            prompt.into(),
            options.clone(),
            Some(capacity),
        )
    }

    /// Execute a callback-driven stream asynchronously without blocking the executor.
    pub fn send_stream<F>(
        &self,
        prompt: impl Into<String>,
        options: &AsyncChatSendOptions,
        on_event: F,
    ) -> impl Future<Output = Result<TimingSnapshot>> + Send + 'static
    where
        F: FnMut(StreamEvent) -> bool + Send + 'static,
    {
        let client = Arc::clone(self.client);
        let prompt_owned = prompt.into();
        let options_owned = options.clone();
        let token = options_owned.stream_token();
        spawn_c_task(token.as_ref().ok().cloned(), move || {
            client
                .chats()
                .send_stream(&prompt_owned, &options_owned.borrowed(&token?), on_event)
        })
    }

    pub fn list_page(
        &self,
        cursor: Option<&str>,
        limit: u32,
    ) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cursor_owned = cursor.map(str::to_owned);
        spawn_c_task(None, move || {
            client.chats().list_page(cursor_owned.as_deref(), limit)
        })
    }

    pub fn get(&self, chat_id: &str) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cid = chat_id.to_owned();
        spawn_c_task(None, move || client.chats().get(&cid))
    }

    pub fn rename(
        &self,
        chat_id: &str,
        title: &str,
    ) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cid = chat_id.to_owned();
        let title_owned = title.to_owned();
        spawn_c_task(None, move || client.chats().rename(&cid, &title_owned))
    }

    pub fn delete(&self, chat_id: &str) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cid = chat_id.to_owned();
        spawn_c_task(None, move || client.chats().delete(&cid))
    }

    pub fn branch(
        &self,
        chat_id: &str,
        message_id: &str,
    ) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cid = chat_id.to_owned();
        let mid = message_id.to_owned();
        spawn_c_task(None, move || client.chats().branch(&cid, &mid))
    }

    /// Fluent async builder (`client.chats().send("Hi").model("...").collect().await` or `.stream()`).
    pub fn send(&self, prompt: impl Into<String>) -> AsyncChatSendBuilder {
        AsyncChatSendBuilder {
            client: Arc::clone(self.client),
            prompt: prompt.into(),
            options: AsyncChatSendOptions::default(),
        }
    }

    /// Return an owned async handle bound to a single conversation ID.
    pub fn chat(&self, chat_id: impl Into<String>) -> AsyncChatHandle {
        AsyncChatHandle {
            client: Arc::clone(self.client),
            chat_id: chat_id.into(),
        }
    }

    pub fn list_chats(
        &self,
        cursor: Option<&str>,
        limit: u32,
    ) -> impl Future<Output = Result<ChatPage>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cursor_owned = cursor.map(str::to_owned);
        spawn_c_task(None, move || {
            client.chats().list_chats(cursor_owned.as_deref(), limit)
        })
    }

    pub fn move_to_project(
        &self,
        chat_id: &str,
        project_id: Option<&str>,
    ) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cid = chat_id.to_owned();
        let pid = project_id.map(str::to_owned);
        spawn_c_task(None, move || {
            client.chats().move_to_project(&cid, pid.as_deref())
        })
    }

    pub fn prepare(&self, chat_id: &str) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cid = chat_id.to_owned();
        spawn_c_task(None, move || client.chats().prepare(&cid))
    }

    pub fn download_resource(
        &self,
        chat_id: &str,
        resource_uri: &str,
    ) -> impl Future<Output = Result<DownloadedResource>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cid = chat_id.to_owned();
        let uri = resource_uri.to_owned();
        spawn_c_task(None, move || client.chats().download_resource(&cid, &uri))
    }
}

/// Fluent asynchronous message builder returned by [`AsyncChatsView::send`].
pub struct AsyncChatSendBuilder {
    client: Arc<Client>,
    prompt: String,
    options: AsyncChatSendOptions,
}

impl AsyncChatSendBuilder {
    pub fn chat_id(mut self, id: impl Into<String>) -> Self {
        self.options.chat_id = Some(id.into());
        self
    }

    pub fn model(mut self, model: impl Into<String>) -> Self {
        self.options.model = Some(model.into());
        self
    }

    pub fn effort(mut self, effort: impl Into<String>) -> Self {
        self.options.effort = Some(effort.into());
        self
    }

    pub fn tool(mut self, tool: ToolKind) -> Self {
        self.options.tool = tool;
        self
    }

    pub fn tool_timeout_ms(mut self, timeout_ms: u32) -> Self {
        self.options.tool_timeout_ms = timeout_ms;
        self
    }

    pub fn temporary(mut self, temporary: bool) -> Self {
        self.options.temporary = temporary;
        self
    }

    pub fn cancel_token(mut self, token: CancelToken) -> Self {
        self.options.cancel_token = Some(token);
        self
    }

    pub fn project_id(mut self, project_id: impl Into<String>) -> Self {
        self.options.project_id = Some(project_id.into());
        self
    }

    pub fn attachment(mut self, attachment: AttachmentInput) -> Self {
        self.options.attachments.push(attachment);
        self
    }

    pub fn attachments(mut self, attachments: Vec<AttachmentInput>) -> Self {
        self.options.attachments = attachments;
        self
    }

    pub fn edit(mut self, message_id: impl Into<String>) -> Self {
        self.options.action = MessageAction::Edit;
        self.options.target_message_id = Some(message_id.into());
        self
    }

    pub fn retry(mut self, message_id: impl Into<String>) -> Self {
        self.options.action = MessageAction::Retry;
        self.options.target_message_id = Some(message_id.into());
        self
    }

    /// Create an operation without dispatching the send until first polled.
    pub fn operation(self) -> Result<crate::AsyncMessageOperation> {
        let Self {
            client,
            prompt,
            mut options,
        } = self;
        let parent = options.cancel_token.take();
        let op = crate::MessageOperation::with_context(
            crate::OperationContext {
                prompt,
                model: options.model.take(),
                effort: options.effort.take(),
                resource_id: options.chat_id.clone(),
                ..Default::default()
            },
            parent.as_ref(),
            client.routes.hooks(),
            Box::new(move |request, token, emit| {
                let mut opts = options.borrowed(token);
                opts.model = request.model.as_deref();
                opts.effort = request.effort.as_deref();
                client.chats().send_stream(&request.prompt, &opts, emit)
            }),
        )?;
        Ok(crate::AsyncMessageOperation::new(op))
    }

    pub fn stream(self) -> ChatStream {
        ChatStream::start(self.client, self.prompt, self.options, None)
    }

    pub fn stream_bounded(self, capacity: std::num::NonZeroUsize) -> ChatStream {
        ChatStream::start(self.client, self.prompt, self.options, Some(capacity))
    }

    pub async fn collect(self) -> Result<Response> {
        let mut s = self.stream();
        s.collect_response().await
    }
}

/// Owned asynchronous handle bound to a single conversation ID.
#[derive(Debug, Clone)]
pub struct AsyncChatHandle {
    client: Arc<Client>,
    chat_id: String,
}

impl AsyncChatHandle {
    pub fn ask(&self, text: impl Into<String>) -> Result<crate::AsyncMessageOperation> {
        self.send(text).operation()
    }

    pub fn id(&self) -> &str {
        &self.chat_id
    }

    pub fn send(&self, prompt: impl Into<String>) -> AsyncChatSendBuilder {
        AsyncChatSendBuilder {
            client: Arc::clone(&self.client),
            prompt: prompt.into(),
            options: AsyncChatSendOptions {
                chat_id: Some(self.chat_id.clone()),
                ..Default::default()
            },
        }
    }

    pub fn edit(
        &self,
        message_id: impl Into<String>,
        new_prompt: impl Into<String>,
    ) -> AsyncChatSendBuilder {
        self.send(new_prompt).edit(message_id)
    }

    pub fn retry(&self, message_id: impl Into<String>) -> AsyncChatSendBuilder {
        self.send("").retry(message_id)
    }

    pub fn get(&self) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(&self.client);
        let cid = self.chat_id.clone();
        spawn_c_task(None, move || client.chats().get(&cid))
    }

    pub fn rename(&self, title: &str) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(&self.client);
        let cid = self.chat_id.clone();
        let t = title.to_owned();
        spawn_c_task(None, move || client.chats().rename(&cid, &t))
    }

    pub fn delete(&self) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(&self.client);
        let cid = self.chat_id.clone();
        spawn_c_task(None, move || client.chats().delete(&cid))
    }

    pub fn branch(
        &self,
        message_id: &str,
    ) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(&self.client);
        let cid = self.chat_id.clone();
        let mid = message_id.to_owned();
        spawn_c_task(None, move || client.chats().branch(&cid, &mid))
    }

    pub fn move_to_project(
        &self,
        project_id: Option<&str>,
    ) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(&self.client);
        let cid = self.chat_id.clone();
        let pid = project_id.map(str::to_owned);
        spawn_c_task(None, move || {
            client.chats().move_to_project(&cid, pid.as_deref())
        })
    }

    pub fn prepare(&self) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(&self.client);
        let cid = self.chat_id.clone();
        spawn_c_task(None, move || client.chats().prepare(&cid))
    }

    pub fn download_resource(
        &self,
        resource_uri: &str,
    ) -> impl Future<Output = Result<DownloadedResource>> + Send + 'static {
        let client = Arc::clone(&self.client);
        let cid = self.chat_id.clone();
        let uri = resource_uri.to_owned();
        spawn_c_task(None, move || client.chats().download_resource(&cid, &uri))
    }
}

impl AsyncModelsView<'_> {
    pub fn list(
        &self,
        force_refresh: bool,
    ) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(None, move || client.models().list(force_refresh))
    }

    pub fn catalog(
        &self,
        force_refresh: bool,
    ) -> impl Future<Output = Result<ModelCatalog>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(None, move || client.models().catalog(force_refresh))
    }
}

impl AsyncProjectsView<'_> {
    pub fn project(&self, id: impl Into<String>) -> crate::AsyncProjectHandle {
        crate::AsyncProjectHandle {
            client: AsyncClient::from_shared(Arc::clone(self.client)),
            id: id.into(),
        }
    }

    pub async fn list(&self, limit: usize) -> Result<Vec<crate::ProjectInfo>> {
        let mut pager = crate::resources::Pager::new(limit);
        while let Some((cursor, size)) = pager.request() {
            let page = self.list_projects(cursor, size).await?;
            if !pager.push(page.items, page.next_cursor)? {
                break;
            }
        }
        Ok(pager.items)
    }

    pub fn list_page(
        &self,
        cursor: Option<&str>,
        limit: u32,
    ) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cursor_owned = cursor.map(str::to_owned);
        spawn_c_task(None, move || {
            client.projects().list_page(cursor_owned.as_deref(), limit)
        })
    }

    pub fn list_projects(
        &self,
        cursor: Option<&str>,
        limit: u32,
    ) -> impl Future<Output = Result<ProjectPage>> + Send + 'static {
        let client = Arc::clone(self.client);
        let cursor_owned = cursor.map(str::to_owned);
        spawn_c_task(None, move || {
            client.projects().list_projects(cursor_owned.as_deref(), limit)
        })
    }

    pub fn get(
        &self,
        project_id: &str,
    ) -> impl Future<Output = Result<ProjectInfo>> + Send + 'static {
        let client = Arc::clone(self.client);
        let pid = project_id.to_owned();
        spawn_c_task(None, move || client.projects().get(&pid))
    }

    pub fn create(
        &self,
        name: &str,
        instructions: &str,
    ) -> impl Future<Output = Result<ProjectInfo>> + Send + 'static {
        let client = Arc::clone(self.client);
        let n = name.to_owned();
        let inst = instructions.to_owned();
        spawn_c_task(None, move || client.projects().create(&n, &inst))
    }

    pub fn update(
        &self,
        project_id: &str,
        name: Option<&str>,
        instructions: Option<&str>,
    ) -> impl Future<Output = Result<ProjectInfo>> + Send + 'static {
        let client = Arc::clone(self.client);
        let pid = project_id.to_owned();
        let n = name.map(str::to_owned);
        let inst = instructions.map(str::to_owned);
        spawn_c_task(None, move || {
            client
                .projects()
                .update(&pid, n.as_deref(), inst.as_deref())
        })
    }

    pub fn delete(&self, project_id: &str) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(self.client);
        let pid = project_id.to_owned();
        spawn_c_task(None, move || client.projects().delete(&pid))
    }

    pub fn list_attachments(
        &self,
        project_id: &str,
    ) -> impl Future<Output = Result<Vec<AttachmentInfo>>> + Send + 'static {
        let client = Arc::clone(self.client);
        let pid = project_id.to_owned();
        spawn_c_task(None, move || client.projects().list_attachments(&pid))
    }

    pub fn upload_attachment(
        &self,
        project_id: &str,
        filename: &str,
        mime_type: &str,
        data: Vec<u8>,
    ) -> impl Future<Output = Result<AttachmentInfo>> + Send + 'static {
        let client = Arc::clone(self.client);
        let pid = project_id.to_owned();
        let fname = filename.to_owned();
        let mime = mime_type.to_owned();
        spawn_c_task(None, move || {
            client
                .projects()
                .upload_attachment(&pid, &fname, &mime, &data)
        })
    }

    pub fn list_chats(
        &self,
        project_id: &str,
        limit: u32,
        cursor: Option<&str>,
    ) -> impl Future<Output = Result<ChatPage>> + Send + 'static {
        let client = Arc::clone(self.client);
        let pid = project_id.to_owned();
        let cur = cursor.map(str::to_owned);
        spawn_c_task(None, move || {
            client.projects().list_chats(&pid, limit, cur.as_deref())
        })
    }

    pub fn options(&self) -> impl Future<Output = Result<ProjectOptions>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(None, move || client.projects().options())
    }

    pub fn delete_attachment(
        &self,
        project_id: &str,
        attachment_id: &str,
    ) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(self.client);
        let pid = project_id.to_owned();
        let aid = attachment_id.to_owned();
        spawn_c_task(None, move || client.projects().delete_attachment(&pid, &aid))
    }
}

pub struct AsyncAudioStream {
    inner: Arc<Mutex<Option<AudioStream>>>,
}

impl AsyncAudioStream {
    pub fn push(&self, chunk: Vec<u8>) -> impl Future<Output = Result<()>> + Send + 'static {
        let inner = Arc::clone(&self.inner);
        spawn_c_task(None, move || {
            let mut guard = inner.lock().unwrap_or_else(|p| p.into_inner());
            let stream = guard
                .as_mut()
                .ok_or_else(|| spawn_error("Audio stream is already finished or closed"))?;
            stream.push(&chunk)
        })
    }

    pub fn finish(&self) -> impl Future<Output = Result<TranscriptionResult>> + Send + 'static {
        let inner = Arc::clone(&self.inner);
        spawn_c_task(None, move || {
            let stream = {
                let mut guard = inner.lock().unwrap_or_else(|p| p.into_inner());
                guard
                    .take()
                    .ok_or_else(|| spawn_error("Audio stream is already finished or closed"))?
            };
            stream.finish()
        })
    }

    pub fn cancel(&self) -> impl Future<Output = Result<()>> + Send + 'static {
        let inner = Arc::clone(&self.inner);
        spawn_c_task(None, move || {
            let mut guard = inner.lock().unwrap_or_else(|p| p.into_inner());
            if let Some(stream) = guard.as_mut() {
                stream.cancel()?;
            }
            Ok(())
        })
    }
}

impl AsyncAudioView<'_> {
    pub fn limits(&self) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(None, move || client.audio().limits())
    }

    pub fn limits_info(&self) -> impl Future<Output = Result<AudioLimits>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(None, move || client.audio().limits_info())
    }

    pub fn open_stream<F>(
        &self,
        config: AudioConfig,
        cancel_token: Option<CancelToken>,
        on_event: F,
    ) -> impl Future<Output = Result<AsyncAudioStream>> + Send + 'static
    where
        F: FnMut(TranscriptionEvent) + Send + 'static,
    {
        let client = Arc::clone(self.client);
        spawn_c_task(cancel_token.clone(), move || {
            let stream = client
                .audio()
                .open_stream(&config, cancel_token.as_ref(), on_event)?;
            Ok(AsyncAudioStream {
                inner: Arc::new(Mutex::new(Some(stream))),
            })
        })
    }

    pub fn transcribe(
        &self,
        audio_bytes: Vec<u8>,
        config: AudioConfig,
        cancel_token: Option<CancelToken>,
    ) -> impl Future<Output = Result<TranscriptionResult>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(cancel_token.clone(), move || {
            client
                .audio()
                .transcribe(&audio_bytes, &config, cancel_token.as_ref())
        })
    }

    pub fn transcribe_stream<F>(
        &self,
        audio_bytes: Vec<u8>,
        config: AudioConfig,
        cancel_token: Option<CancelToken>,
        on_event: F,
    ) -> impl Future<Output = Result<TranscriptionResult>> + Send + 'static
    where
        F: FnMut(TranscriptionEvent) + Send + 'static,
    {
        let client = Arc::clone(self.client);
        spawn_c_task(cancel_token.clone(), move || {
            client
                .audio()
                .transcribe_stream(&audio_bytes, &config, cancel_token.as_ref(), on_event)
        })
    }
}

impl AsyncResearchView<'_> {
    pub async fn wait(
        &self,
        session: ResearchSession,
        interval: Duration,
        timeout: Duration,
        parent: Option<&CancelToken>,
    ) -> Result<ResearchSession> {
        let token = parent.map_or_else(CancelToken::new, CancelToken::child)?;
        let client = Arc::clone(self.client);
        spawn_c_task(Some(token.clone()), move || {
            client
                .research()
                .wait(session, interval, timeout, Some(&token))
        })
        .await
    }

    pub fn start(
        &self,
        prompt: &str,
        chat_id: Option<&str>,
        model_id: Option<&str>,
        cancel_token: Option<CancelToken>,
    ) -> impl Future<Output = Result<ResearchSession>> + Send + 'static {
        let client = Arc::clone(self.client);
        let p = prompt.to_owned();
        let cid = chat_id.map(str::to_owned);
        let mid = model_id.map(str::to_owned);
        spawn_c_task(cancel_token.clone(), move || {
            client
                .research()
                .start(&p, cid.as_deref(), mid.as_deref(), cancel_token.as_ref())
        })
    }

    pub fn approve(
        &self,
        session_id: &str,
        chat_id: Option<&str>,
        cancel_token: Option<CancelToken>,
    ) -> impl Future<Output = Result<ResearchSession>> + Send + 'static {
        let client = Arc::clone(self.client);
        let sid = session_id.to_owned();
        let cid = chat_id.map(str::to_owned);
        spawn_c_task(cancel_token.clone(), move || {
            client
                .research()
                .approve(&sid, cid.as_deref(), cancel_token.as_ref())
        })
    }

    pub fn poll(
        &self,
        session_id: &str,
        chat_id: Option<&str>,
        cancel_token: Option<CancelToken>,
    ) -> impl Future<Output = Result<ResearchSession>> + Send + 'static {
        let client = Arc::clone(self.client);
        let sid = session_id.to_owned();
        let cid = chat_id.map(str::to_owned);
        spawn_c_task(cancel_token.clone(), move || {
            client
                .research()
                .poll(&sid, cid.as_deref(), cancel_token.as_ref())
        })
    }

    pub fn cancel(&self, session_id: &str) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(self.client);
        let sid = session_id.to_owned();
        spawn_c_task(None, move || client.research().cancel(&sid))
    }
}
