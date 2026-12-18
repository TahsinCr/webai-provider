//! One lazy send with a shared terminal result and replayable events.
use crate::{
    sys, CancelToken, ErrorKind, OperationState, Response, Result, StreamEvent, StreamEventKind,
    TimingSnapshot, WebAIError,
};
use std::collections::HashMap;
use std::future::poll_fn;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
use std::task::{Poll, Waker};
use std::thread::{self, ThreadId};
use std::time::{Duration, Instant};

type SendJob<'a> = Box<
    dyn FnOnce(
            &OperationContext,
            &CancelToken,
            &mut dyn FnMut(StreamEvent) -> bool,
        ) -> Result<TimingSnapshot>
        + Send
        + 'a,
>;
type Outcome = Result<Arc<Response>>;

pub(crate) fn local_error(status: i32, code: &str, message: &str) -> WebAIError {
    WebAIError {
        status,
        kind: ErrorKind::from_status(status),
        code: code.into(),
        message: message.into(),
        provider: String::new(),
        http_status: 0,
        retry_after_ms: None,
        message_submitted: None,
        capability: 0,
        fatal: status != sys::WP_ERR_CANCELLED,
    }
}

fn cancelled() -> WebAIError {
    local_error(
        sys::WP_ERR_CANCELLED,
        "cancelled",
        "Message operation cancelled",
    )
}

/// Editable request fields for a lazy send. Never contains account credentials.
#[derive(Clone, Debug, Default)]
pub struct OperationContext {
    pub prompt: String,
    pub model: Option<String>,
    pub effort: Option<String>,
    pub resource_id: Option<String>,
    pub metadata: HashMap<String, String>,
}

/// Ordered callbacks for a single send. A failed before hook prevents dispatch.
/// Other hook failures are available via hook_errors() and do not replace the send result.
pub trait OperationHook: Send + Sync {
    fn before_send(&self, request: &mut OperationContext) -> Result<()> {
        self.before(&request.prompt)
    }
    fn before(&self, _text: &str) -> Result<()> {
        Ok(())
    }
    fn on_event(&self, _event: &StreamEvent) -> Result<()> {
        Ok(())
    }
    fn on_success(&self, _response: &Response) -> Result<()> {
        Ok(())
    }
    fn on_error(&self, _error: &WebAIError) -> Result<()> {
        Ok(())
    }
    fn on_cancelled(&self) -> Result<()> {
        Ok(())
    }
    fn on_finally(&self, _state: OperationState) -> Result<()> {
        Ok(())
    }
}

pub(crate) type Hook = Arc<dyn OperationHook>;
pub(crate) type Listener = Arc<dyn Fn(&StreamEvent) + Send + Sync>;

/// Hold this guard while the registration should apply to new sends.
#[must_use]
pub struct Subscription {
    remove: Option<Box<dyn FnOnce() + Send + Sync>>,
}

impl Drop for Subscription {
    fn drop(&mut self) {
        if let Some(remove) = self.remove.take() {
            remove();
        }
    }
}

/// Borrowed, account-free envelope delivered synchronously on the emitting thread.
#[derive(Clone, Copy, Debug)]
pub struct SdkEvent<'a> {
    pub name: &'a str,
    pub resource_id: &'a str,
    pub related_id: Option<&'a str>,
    pub stream: Option<&'a StreamEvent>,
}

pub(crate) type SdkListener = Arc<dyn Fn(SdkEvent<'_>) + Send + Sync>;

/// Subscriptions are scoped to this bus. No callback runs under its registry lock.
#[derive(Default, Clone)]
pub struct SdkEvents {
    handlers: Arc<Mutex<Vec<SdkListener>>>,
}

impl SdkEvents {
    pub fn subscribe(
        &self,
        filter: impl Fn(SdkEvent<'_>) -> bool + Send + Sync + 'static,
        listener: impl Fn(SdkEvent<'_>) + Send + Sync + 'static,
    ) -> Subscription {
        register(
            &self.handlers,
            Arc::new(move |event| {
                if filter(event) {
                    listener(event);
                }
            }),
        )
    }

    pub(crate) fn snapshot(&self) -> Vec<SdkListener> {
        self.handlers.lock().unwrap().clone()
    }

    pub fn publish(&self, name: &str, resource_id: &str, related_id: Option<&str>) {
        Self::deliver(
            &self.snapshot(),
            SdkEvent {
                name,
                resource_id,
                related_id,
                stream: None,
            },
        );
    }

    fn deliver(handlers: &[SdkListener], event: SdkEvent<'_>) {
        for callback in handlers {
            let _ = catch_unwind(AssertUnwindSafe(|| callback(event)));
        }
    }

    pub(crate) fn stream(handlers: &[SdkListener], resource_id: &str, event: &StreamEvent) {
        if handlers.is_empty() {
            return;
        }
        let name = match event.kind {
            StreamEventKind::ThinkingBegin => "thinking.begin",
            StreamEventKind::ThinkingDelta => "thinking.delta",
            StreamEventKind::ThinkingReplace => "thinking.replace",
            StreamEventKind::ThinkingEnd => "thinking.end",
            StreamEventKind::OutputBegin => "output.begin",
            StreamEventKind::OutputDelta => "output.delta",
            StreamEventKind::OutputReplace => "output.replace",
            StreamEventKind::OutputEnd => "output.end",
            StreamEventKind::GenerationEnd => "generation.end",
            StreamEventKind::VerificationBegin => "verification.begin",
            StreamEventKind::ResponsePartsResolved => "response.parts.resolved",
            StreamEventKind::SourceDiscovered => "source.discovered",
            StreamEventKind::ArtifactDiscovered => "artifact.discovered",
            StreamEventKind::ResearchPlanReady => "research.plan.ready",
            StreamEventKind::ResearchProgress => "research.progress",
            StreamEventKind::ToolEvent => "tool.event",
            StreamEventKind::StatusTerminal => "status.terminal",
            StreamEventKind::Unknown(_) => "stream.unknown",
        };
        Self::deliver(
            handlers,
            SdkEvent {
                name,
                resource_id,
                related_id: None,
                stream: Some(event),
            },
        );
    }
}

#[derive(Default)]
pub(crate) struct Routes {
    pub(crate) events: SdkEvents,
    hooks: Arc<Mutex<Vec<Hook>>>,
    listeners: Arc<Mutex<Vec<Listener>>>,
}

fn register<T: ?Sized + Send + Sync + 'static>(
    list: &Arc<Mutex<Vec<Arc<T>>>>,
    item: Arc<T>,
) -> Subscription {
    list.lock().unwrap().push(item.clone());
    let weak = Arc::downgrade(list);
    Subscription {
        remove: Some(Box::new(move || {
            if let Some(list) = weak.upgrade() {
                list.lock()
                    .unwrap()
                    .retain(|other| !Arc::ptr_eq(other, &item));
            }
        })),
    }
}

impl Routes {
    pub(crate) fn add_hook(&self, hook: impl OperationHook + 'static) -> Subscription {
        register(&self.hooks, Arc::new(hook))
    }
    pub(crate) fn listen(
        &self,
        listener: impl Fn(&StreamEvent) + Send + Sync + 'static,
    ) -> Subscription {
        register(&self.listeners, Arc::new(listener))
    }
    pub(crate) fn hooks(&self) -> Vec<Hook> {
        self.hooks.lock().unwrap().clone()
    }
    pub(crate) fn listeners(&self) -> Vec<Listener> {
        self.listeners.lock().unwrap().clone()
    }
}

pub(crate) fn route(listeners: &[Listener], event: &StreamEvent) {
    for callback in listeners {
        let _ = catch_unwind(AssertUnwindSafe(|| callback(event)));
    }
}

fn invoke(callback: impl FnOnce() -> Result<()>) -> Result<()> {
    catch_unwind(AssertUnwindSafe(callback)).unwrap_or_else(|_| {
        Err(local_error(
            sys::WP_ERR_PROVIDER,
            "hook_error",
            "Operation hook panicked",
        ))
    })
}

struct Progress {
    hooks: Vec<Hook>,
    hook_errors: Vec<WebAIError>,
    stage_waiters: usize,
    state: OperationState,
    running_on: Option<ThreadId>,
    events: Vec<StreamEvent>,
    result: Option<Outcome>,
    observers: HashMap<usize, Waker>,
    waiters: HashMap<usize, Waker>,
    next_id: usize,
}

impl Progress {
    fn check_reentry(&self) -> Result<()> {
        if self.running_on == Some(thread::current().id()) {
            return Err(local_error(
                sys::WP_ERR_INVALID_STATE,
                "invalid_state",
                "Cannot await an operation inside its callback",
            ));
        }
        Ok(())
    }

    fn settled(&self) -> Option<&Outcome> {
        if self.running_on.is_none() {
            self.result.as_ref()
        } else {
            None
        }
    }

    fn history(&self) -> &[StreamEvent] {
        match &self.result {
            Some(Ok(response)) => &response.events,
            _ => &self.events,
        }
    }
}

struct Shared {
    original: OperationContext,
    prepared: std::sync::OnceLock<OperationContext>,
    token: CancelToken,
    progress: Mutex<Progress>,
    changed: Condvar,
}

impl Shared {
    fn lock(&self) -> MutexGuard<'_, Progress> {
        self.progress.lock().unwrap_or_else(|p| p.into_inner())
    }

    fn notify(&self, mut progress: MutexGuard<'_, Progress>) {
        let observers = std::mem::take(&mut progress.observers);
        let terminal = progress.result.is_some();
        let waiters = if terminal {
            std::mem::take(&mut progress.waiters)
        } else {
            HashMap::new()
        };
        drop(progress);
        self.changed.notify_all();
        for waker in observers.into_values().chain(waiters.into_values()) {
            waker.wake();
        }
    }

    fn finish(&self, result: Result<TimingSnapshot>) {
        let mut p = self.lock();
        if p.result.is_some() {
            return;
        }
        let result = match (result, p.events.last()) {
            (_, _) if self.token.is_cancelled() => Err(cancelled()),
            (Ok(_), Some(ev))
                if ev.kind == StreamEventKind::StatusTerminal
                    && ev.operation_state == OperationState::Cancelled =>
            {
                Err(cancelled())
            }
            (Ok(_), Some(ev))
                if ev.kind == StreamEventKind::StatusTerminal
                    && ev.operation_state == OperationState::Failed =>
            {
                Err(local_error(sys::WP_ERR_STREAM, "stream_error", &ev.text))
            }
            (result, _) => result,
        };
        p.state = match &result {
            Ok(_) => OperationState::Completed,
            Err(e) if e.kind == ErrorKind::Cancelled => OperationState::Cancelled,
            Err(_) => OperationState::Failed,
        };
        let outcome = result.map(|timing| {
            Arc::new(Response::from_events(
                std::mem::take(&mut p.events),
                Some(timing),
            ))
        });
        // Publish the snapshot before running hooks so stage readers never see
        // an empty history. Waiters are released only after finalization.
        let hooks = std::mem::take(&mut p.hooks);
        let state = p.state;
        p.result = Some(outcome.clone());
        p.running_on = Some(thread::current().id());
        drop(p);
        for hook in &hooks {
            self.report(invoke(|| match &outcome {
                Ok(response) => hook.on_success(response),
                Err(_) if state == OperationState::Cancelled => hook.on_cancelled(),
                Err(e) => hook.on_error(e),
            }));
        }
        for hook in &hooks {
            self.report(invoke(|| hook.on_finally(state)));
        }
        let mut p = self.lock();
        p.running_on = None;
        self.notify(p);
    }

    fn report(&self, result: Result<()>) {
        if let Err(e) = result {
            self.lock().hook_errors.push(e);
        }
    }

    fn stage(
        &self,
        kind: StreamEventKind,
        mut index: usize,
        deadline: Instant,
        detached: &AtomicBool,
    ) -> Result<Option<StreamEvent>> {
        let mut p = self.lock();
        loop {
            if detached.load(Ordering::Acquire) {
                return Err(cancelled());
            }
            let history = p.history();
            if let Some(ev) = history
                .get(index..)
                .unwrap_or_default()
                .iter()
                .find(|ev| ev.kind == kind)
            {
                return Ok(Some(ev.clone()));
            }
            index = index.max(history.len());
            if let Some(result) = p.settled() {
                return result.as_ref().map(|_| None).map_err(Clone::clone);
            }
            if p.running_on == Some(thread::current().id()) {
                return Err(local_error(
                    sys::WP_ERR_INVALID_STATE,
                    "invalid_state",
                    "Cannot wait inside a send callback",
                ));
            }
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(local_error(
                    sys::WP_ERR_INVALID_STATE,
                    "stage_timeout",
                    "Stage deadline exceeded",
                ));
            }
            p.stage_waiters += 1;
            p = self
                .changed
                .wait_timeout(p, remaining)
                .unwrap_or_else(|p| p.into_inner())
                .0;
            p.stage_waiters -= 1;
        }
    }

    fn run(&self, job: SendJob<'_>, mut observer: impl FnMut(&StreamEvent)) {
        let hooks = {
            let mut p = self.lock();
            if p.result.is_some() {
                return;
            }
            p.running_on = Some(thread::current().id());
            p.hooks.clone()
        };
        if self.token.is_cancelled() {
            return self.finish(Err(cancelled()));
        }
        let mut context = (!hooks.is_empty()).then(|| self.original.clone());
        for hook in &hooks {
            let request = context.as_mut().unwrap();
            if let Err(e) = invoke(|| hook.before_send(request)) {
                return self.finish(Err(e));
            }
            if request.resource_id != self.original.resource_id {
                request.resource_id.clone_from(&self.original.resource_id);
            }
            if self.token.is_cancelled() {
                return self.finish(Err(cancelled()));
            }
        }
        let result = catch_unwind(AssertUnwindSafe(|| {
            let request = match context {
                Some(value) => self.prepared.get_or_init(|| value),
                None => &self.original,
            };
            job(request, &self.token, &mut |event| {
                if self.token.is_cancelled() {
                    return false;
                }
                for hook in &hooks {
                    self.report(invoke(|| hook.on_event(&event)));
                }
                observer(&event);
                let mut p = self.lock();
                if p.result.is_some() {
                    return false;
                }
                p.state = OperationState::Streaming;
                p.events.push(event);
                if !p.observers.is_empty() || p.stage_waiters > 0 {
                    self.notify(p);
                }
                !self.token.is_cancelled()
            })
        }))
        .unwrap_or_else(|_| {
            Err(local_error(
                sys::WP_ERR_PROVIDER,
                "provider_error",
                "Message worker panicked",
            ))
        });
        self.finish(result);
    }
}

/// A message draft and its response. Cloning shares the same send.
#[derive(Clone)]
pub struct MessageOperation<'a> {
    shared: Arc<Shared>,
    job: Arc<Mutex<Option<SendJob<'a>>>>,
}

impl<'a> MessageOperation<'a> {
    #[cfg(test)]
    pub(crate) fn new(
        text: String,
        parent: Option<&CancelToken>,
        job: SendJob<'a>,
    ) -> Result<Self> {
        Self::with_context(
            OperationContext {
                prompt: text,
                ..Default::default()
            },
            parent,
            Vec::new(),
            job,
        )
    }

    pub(crate) fn with_context(
        original: OperationContext,
        parent: Option<&CancelToken>,
        hooks: Vec<Hook>,
        job: SendJob<'a>,
    ) -> Result<Self> {
        let token = parent.map_or_else(CancelToken::new, CancelToken::child)?;
        Ok(Self {
            shared: Arc::new(Shared {
                original,
                prepared: Default::default(),
                token,
                changed: Condvar::new(),
                progress: Mutex::new(Progress {
                    hooks,
                    hook_errors: Vec::new(),
                    stage_waiters: 0,
                    state: OperationState::Pending,
                    running_on: None,
                    events: Vec::new(),
                    result: None,
                    observers: HashMap::new(),
                    waiters: HashMap::new(),
                    next_id: 0,
                }),
            }),
            job: Arc::new(Mutex::new(Some(job))),
        })
    }

    fn claim(&self) -> Option<SendJob<'a>> {
        let mut p = self.shared.lock();
        if p.state != OperationState::Pending {
            return None;
        }
        p.state = OperationState::Sending;
        self.job.lock().unwrap().take()
    }

    pub fn text(&self) -> &str {
        &self.context().prompt
    }
    pub fn context(&self) -> &OperationContext {
        self.shared.prepared.get().unwrap_or(&self.shared.original)
    }
    pub fn state(&self) -> OperationState {
        self.shared.lock().state
    }
    pub fn response(&self) -> Option<Arc<Response>> {
        self.shared.lock().result.as_ref()?.as_ref().ok().cloned()
    }
    pub fn cancel(&self) {
        if self.shared.lock().result.is_some() {
            return;
        }
        self.shared.token.cancel();
        // An active callback owns its event until it returns. Let that sender
        // record it before publishing cancellation and running lifecycle hooks.
        if self.shared.lock().running_on.is_none() {
            self.shared.finish(Err(cancelled()));
        }
        let pending = self.job.lock().unwrap().take();
        drop(pending);
    }

    pub fn add_hook(&self, hook: impl OperationHook + 'static) -> Result<()> {
        let mut p = self.shared.lock();
        if p.state != OperationState::Pending {
            return Err(local_error(
                sys::WP_ERR_INVALID_STATE,
                "invalid_state",
                "Register hooks before starting",
            ));
        }
        p.hooks.push(Arc::new(hook));
        Ok(())
    }
    pub fn hook_errors(&self) -> Vec<WebAIError> {
        self.shared.lock().hook_errors.clone()
    }

    /// Run a borrowed send in a caller-supplied scope. Timeout detaches just this waiter.
    pub fn wait_for<'scope, 'env: 'scope>(
        &self,
        scope: &'scope thread::Scope<'scope, 'env>,
        kind: StreamEventKind,
        timeout: Duration,
    ) -> Result<Option<StreamEvent>>
    where
        'a: 'scope,
    {
        let deadline = deadline(timeout)?;
        if let Some(job) = self.claim() {
            let shared = self.shared.clone();
            if let Err(e) =
                thread::Builder::new().spawn_scoped(scope, move || shared.run(job, |_| {}))
            {
                self.shared.finish(Err(local_error(
                    sys::WP_ERR_PROVIDER,
                    "spawn_error",
                    &e.to_string(),
                )));
            }
        }
        self.shared
            .stage(kind, 0, deadline, &AtomicBool::new(false))
    }

    pub fn start(&self) -> Outcome {
        self.wait()
    }

    pub fn wait(&self) -> Outcome {
        if let Some(job) = self.claim() {
            self.shared.run(job, |_| {});
        }
        let mut p = self.shared.lock();
        loop {
            if let Some(result) = p.settled() {
                return result.clone();
            }
            if p.running_on == Some(thread::current().id()) {
                return Err(local_error(
                    sys::WP_ERR_INVALID_STATE,
                    "invalid_state",
                    "Cannot wait in the send callback",
                ));
            }
            p = self
                .shared
                .changed
                .wait(p)
                .unwrap_or_else(|e| e.into_inner());
        }
    }

    /// The first caller observes live events on its own thread. Later callers replay history.
    pub fn stream(&self, mut observer: impl FnMut(&StreamEvent)) -> Outcome {
        if let Some(job) = self.claim() {
            self.shared.run(job, observer);
            self.wait()
        } else {
            let result = self.wait();
            match &result {
                Ok(response) => response.events.iter().for_each(observer),
                Err(_) => {
                    let events = self.shared.lock().events.clone();
                    for ev in &events {
                        observer(ev);
                    }
                }
            }
            result
        }
    }
}

fn deadline(timeout: Duration) -> Result<Instant> {
    Instant::now().checked_add(timeout).ok_or_else(|| {
        local_error(
            sys::WP_ERR_INVALID_ARG,
            "invalid_arg",
            "Stage deadline overflows the clock",
        )
    })
}

struct StageGuard {
    shared: Arc<Shared>,
    detached: Arc<AtomicBool>,
}
impl Drop for StageGuard {
    fn drop(&mut self) {
        let _lock = self.shared.lock();
        self.detached.store(true, Ordering::Release);
        self.shared.changed.notify_all();
    }
}

struct AsyncOwner {
    operation: MessageOperation<'static>,
}
impl Drop for AsyncOwner {
    fn drop(&mut self) {
        self.operation.cancel();
    }
}

/// The last handle cancels an unfinished send. Dropping one waiter only detaches it.
#[derive(Clone)]
pub struct AsyncMessageOperation(Arc<AsyncOwner>);

struct StageSubscription<'a> {
    shared: &'a Shared,
    id: usize,
}
impl Drop for StageSubscription<'_> {
    fn drop(&mut self) {
        let mut p = self.shared.lock();
        let waker = p
            .observers
            .remove(&self.id)
            .or_else(|| p.waiters.remove(&self.id));
        drop(p);
        drop(waker);
    }
}

impl AsyncMessageOperation {
    pub(crate) fn new(op: MessageOperation<'static>) -> Self {
        Self(Arc::new(AsyncOwner { operation: op }))
    }
    fn inner(&self) -> &MessageOperation<'static> {
        &self.0.operation
    }
    pub fn cancel(&self) {
        self.inner().cancel();
    }
    pub fn state(&self) -> OperationState {
        self.inner().state()
    }
    pub fn text(&self) -> &str {
        self.inner().text()
    }
    pub fn context(&self) -> &OperationContext {
        self.inner().context()
    }
    pub fn response(&self) -> Option<Arc<Response>> {
        self.inner().response()
    }

    pub fn add_hook(&self, hook: impl OperationHook + 'static) -> Result<()> {
        self.inner().add_hook(hook)
    }
    pub fn hook_errors(&self) -> Vec<WebAIError> {
        self.inner().hook_errors()
    }
    fn dispatch(&self) {
        let inner = self.inner();
        if let Some(job) = inner.claim() {
            let shared = inner.shared.clone();
            if let Err(e) =
                crate::async_client::dispatch_message(Box::new(move || shared.run(job, |_| {})))
            {
                inner.shared.finish(Err(e));
            }
        }
    }
    /// A timed observer uses a blocking worker, released on completion, timeout or drop.
    pub async fn wait_for_timeout(
        &self,
        kind: StreamEventKind,
        timeout: Duration,
    ) -> Result<Option<StreamEvent>> {
        self.inner().shared.lock().check_reentry()?;
        let deadline = deadline(timeout)?;
        self.dispatch();
        let shared = self.inner().shared.clone();
        let detached = Arc::new(AtomicBool::new(false));
        let _guard = StageGuard {
            shared: shared.clone(),
            detached: detached.clone(),
        };
        crate::spawn_c_task(None, move || shared.stage(kind, 0, deadline, &detached)).await
    }

    async fn observe<T>(
        &self,
        terminal_only: bool,
        mut read: impl FnMut(&Progress) -> Option<T>,
    ) -> T {
        self.dispatch();
        let inner = self.inner();
        let shared = &inner.shared;
        let id = {
            let mut p = shared.lock();
            p.next_id += 1;
            p.next_id
        };
        let subscription = StageSubscription { shared, id };
        poll_fn(|cx| {
            let waker = cx.waker().clone();
            let mut p = shared.lock();
            if let Some(value) = read(&p) {
                return Poll::Ready(value);
            }
            let listeners = if terminal_only {
                &mut p.waiters
            } else {
                &mut p.observers
            };
            let old = listeners.insert(subscription.id, waker);
            drop(p);
            drop(old);
            Poll::Pending
        })
        .await
    }

    pub async fn start(&self) -> Outcome {
        self.wait().await
    }
    pub async fn wait(&self) -> Outcome {
        self.observe(true, |p| {
            if let Err(e) = p.check_reentry() {
                return Some(Err(e));
            }
            p.settled().cloned()
        })
        .await
    }
    pub fn stream(&self) -> MessageEvents {
        MessageEvents {
            op: self.clone(),
            index: 0,
            done: false,
        }
    }
    pub async fn wait_for(&self, kind: StreamEventKind) -> Result<Option<StreamEvent>> {
        let mut index = 0;
        self.observe(false, |p| {
            if let Err(e) = p.check_reentry() {
                return Some(Err(e));
            }
            let events = p.history();
            let found = events[index..].iter().find(|ev| ev.kind == kind);
            index = events.len();
            if let Some(ev) = found {
                return Some(Ok(Some(ev.clone())));
            }
            p.settled()
                .map(|result| result.as_ref().map(|_| None).map_err(Clone::clone))
        })
        .await
    }
}

/// An independent cursor into a shared operation's replayable history.
pub struct MessageEvents {
    op: AsyncMessageOperation,
    index: usize,
    done: bool,
}
impl MessageEvents {
    pub async fn next(&mut self) -> Option<Result<StreamEvent>> {
        if self.done {
            return None;
        }
        let index = self.index;
        let next = self
            .op
            .observe(false, |p| {
                if let Err(e) = p.check_reentry() {
                    return Some(Some(Err(e)));
                }
                if let Some(ev) = p.history().get(index) {
                    return Some(Some(Ok(ev.clone())));
                }
                p.settled()
                    .map(|result| result.as_ref().err().cloned().map(Err))
            })
            .await;
        if matches!(next, Some(Ok(_))) {
            self.index += 1;
        } else {
            self.done = true;
        }
        next
    }
}
