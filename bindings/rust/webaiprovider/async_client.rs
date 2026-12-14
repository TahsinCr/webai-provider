use std::collections::VecDeque;
use std::future::Future;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::pin::Pin;
use std::sync::{Arc, Condvar, Mutex, OnceLock};
use std::task::{Context, Poll, Waker};
use std::thread;
use std::time::Duration;

use crate::client::{Account, CancelToken, ChatSendOptions, Client, ClientOptions, Runtime};
use crate::error::{ErrorKind, Result, WebAIError};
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
        if st.idle_workers > 0 {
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
    pub temporary: bool,
    pub cancel_token: Option<CancelToken>,
}

impl From<&ChatSendOptions<'_>> for AsyncChatSendOptions {
    fn from(opts: &ChatSendOptions<'_>) -> Self {
        Self {
            chat_id: opts.chat_id.map(str::to_owned),
            model: opts.model.map(str::to_owned),
            effort: opts.effort.map(str::to_owned),
            tool: opts.tool,
            temporary: opts.temporary,
            cancel_token: opts.cancel_token.cloned(),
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
    cancel_token: Option<CancelToken>,
    timing: Option<TimingSnapshot>,
    finished: bool,
}

struct NextEventFuture<'a> {
    stream: &'a mut ChatStream,
}

impl Future for NextEventFuture<'_> {
    type Output = Option<Result<StreamEvent>>;

    fn poll(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
        if self.stream.finished {
            return Poll::Ready(None);
        }
        enum PollAction {
            Event(StreamEvent),
            Terminal(Result<TimingSnapshot>),
            Pending,
        }

        let action = {
            let mut st = self
                .stream
                .shared
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            if let Some(ev) = st.events.pop_front() {
                PollAction::Event(ev)
            } else if let Some(term) = st.terminal.take() {
                PollAction::Terminal(term)
            } else {
                st.waker = Some(cx.waker().clone());
                PollAction::Pending
            }
        };

        match action {
            PollAction::Event(ev) => Poll::Ready(Some(Ok(ev))),
            PollAction::Terminal(term) => {
                self.stream.finished = true;
                match term {
                    Ok(t) => {
                        self.stream.timing = Some(t);
                        Poll::Ready(None)
                    }
                    Err(err) => Poll::Ready(Some(Err(err))),
                }
            }
            PollAction::Pending => Poll::Pending,
        }
    }
}

impl ChatStream {
    fn start(client: Arc<Client>, prompt: String, options: AsyncChatSendOptions) -> Self {
        let cancel_token = match &options.cancel_token {
            Some(parent) => parent.child().ok(),
            None => CancelToken::new().ok(),
        };

        let shared = Arc::new(Mutex::new(StreamShared {
            events: VecDeque::new(),
            terminal: None,
            aborted: false,
            waker: None,
        }));

        let worker_cancel = cancel_token.clone();
        let worker_shared = Arc::clone(&shared);

        let spawn_res = thread::Builder::new()
            .name("wp-async-stream".to_string())
            .spawn(move || {
                let outcome = catch_unwind(AssertUnwindSafe(|| {
                    let send_opts = ChatSendOptions {
                        chat_id: options.chat_id.as_deref(),
                        model: options.model.as_deref(),
                        effort: options.effort.as_deref(),
                        tool: options.tool,
                        temporary: options.temporary,
                        cancel_token: worker_cancel.as_ref(),
                    };
                    client.chats().send_stream(&prompt, &send_opts, |ev| {
                        let (should_continue, waker) = {
                            let mut st = worker_shared
                                .lock()
                                .unwrap_or_else(|poisoned| poisoned.into_inner());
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
                    })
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
            });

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
            cancel_token,
            timing: None,
            finished: false,
        }
    }

    /// Wait for the next stream event (`None` once the transfer completes).
    pub async fn next(&mut self) -> Option<Result<StreamEvent>> {
        NextEventFuture { stream: self }.await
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
        let mut out = String::new();
        while let Some(item) = self.next().await {
            let ev = item?;
            match ev.kind {
                StreamEventKind::OutputDelta => out.push_str(&ev.text),
                StreamEventKind::OutputReplace => out = ev.text,
                _ => {}
            }
        }
        Ok(out)
    }

    /// Non-blocking poll for synchronous UI loops.
    pub fn try_next(&mut self) -> Option<Result<StreamEvent>> {
        if self.finished {
            return None;
        }
        let mut st = self
            .shared
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if let Some(ev) = st.events.pop_front() {
            return Some(Ok(ev));
        }
        if let Some(term) = st.terminal.take() {
            drop(st);
            self.finished = true;
            return match term {
                Ok(t) => {
                    self.timing = Some(t);
                    None
                }
                Err(err) => Some(Err(err)),
            };
        }
        None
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

    pub fn from_shared(client: Arc<Client>) -> Self {
        Self { inner: client }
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
    /// Start an asynchronous, runtime-agnostic incremental stream immediately.
    pub fn stream(&self, prompt: impl Into<String>, options: &AsyncChatSendOptions) -> ChatStream {
        ChatStream::start(Arc::clone(self.client), prompt.into(), options.clone())
    }

    /// Execute a callback-driven stream asynchronously without blocking the executor.
    pub fn send_stream<F>(
        &self,
        prompt: impl Into<String>,
        options: &AsyncChatSendOptions,
        mut on_event: F,
    ) -> impl Future<Output = Result<TimingSnapshot>> + Send + 'static
    where
        F: FnMut(StreamEvent) -> bool + Send + 'static,
    {
        let client = Arc::clone(self.client);
        let prompt_owned = prompt.into();
        let options_owned = options.clone();
        let cancel_on_drop = options_owned
            .cancel_token
            .as_ref()
            .and_then(|parent| parent.child().ok())
            .or_else(|| CancelToken::new().ok());
        let worker_cancel = cancel_on_drop.clone();

        spawn_c_task(cancel_on_drop, move || {
            let sync_opts = ChatSendOptions {
                chat_id: options_owned.chat_id.as_deref(),
                model: options_owned.model.as_deref(),
                effort: options_owned.effort.as_deref(),
                tool: options_owned.tool,
                temporary: options_owned.temporary,
                cancel_token: worker_cancel.as_ref(),
            };
            client
                .chats()
                .send_stream(&prompt_owned, &sync_opts, |ev| on_event(ev))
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
}

impl AsyncModelsView<'_> {
    pub fn list(&self, force_refresh: bool) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(None, move || client.models().list(force_refresh))
    }
}

impl AsyncProjectsView<'_> {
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
}

impl AsyncAudioView<'_> {
    pub fn limits(&self) -> impl Future<Output = Result<String>> + Send + 'static {
        let client = Arc::clone(self.client);
        spawn_c_task(None, move || client.audio().limits())
    }
}

impl AsyncResearchView<'_> {
    pub fn cancel(&self, session_id: &str) -> impl Future<Output = Result<()>> + Send + 'static {
        let client = Arc::clone(self.client);
        let sid = session_id.to_owned();
        spawn_c_task(None, move || client.research().cancel(&sid))
    }
}
