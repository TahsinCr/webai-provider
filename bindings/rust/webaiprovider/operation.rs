//! Thin sync/async `Operation` wrappers over the C99 `wp_operation_*` state machine.

use std::ffi::c_void;
use std::future::Future;
use std::mem::MaybeUninit;
use std::pin::Pin;
use std::ptr::{null, null_mut};
use std::sync::{Arc, Mutex};
use std::task::{Context, Poll, Waker};

use crate::error::{owned_str_to_string, str_view, ErrorGuard, Result};
use crate::models::{json, Response, SendOptions};
use crate::provider::CancelToken;
use crate::reactor::Reactor;
use crate::stream::{OperationState, ResearchStatus, StreamEvent, StreamEventKind, TimingSnapshot};
use crate::sys;

struct OperationInner {
    raw: *mut sys::wp_operation_t,
}

unsafe impl Send for OperationInner {}
unsafe impl Sync for OperationInner {}

impl Drop for OperationInner {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_operation_destroy(self.raw) };
            self.raw = null_mut();
        }
    }
}

#[derive(Clone)]
struct OperationHandle(Arc<OperationInner>);

impl OperationHandle {
    fn create(client: *mut sys::wp_client_t, prompt: &str, opts: &SendOptions) -> Result<Self> {
        let mut send_opts = unsafe {
            let mut m = MaybeUninit::<sys::wp_chat_send_options_t>::zeroed();
            sys::wp_chat_send_options_init(m.as_mut_ptr());
            m.assume_init()
        };
        send_opts.chat_id = str_view(&opts.chat_id);
        send_opts.prompt = str_view(prompt);
        let model_str = opts
            .model
            .as_ref()
            .and_then(|m| m.model.as_deref())
            .unwrap_or("");
        let effort_str = opts
            .model
            .as_ref()
            .and_then(|m| m.effort.as_deref())
            .unwrap_or("");
        send_opts.model = str_view(model_str);
        send_opts.effort = str_view(effort_str);
        send_opts.tool = opts.tool.to_raw();
        send_opts.tool_timeout_ms = opts.tool_timeout_ms;
        send_opts.temporary = u8::from(opts.temporary);
        send_opts.action = opts.action.to_raw();
        send_opts.target_message_id = str_view(&opts.target_message_id);
        send_opts.project_id = str_view(&opts.project_id);
        send_opts.cancel_token = opts.cancel_token.as_ref().map_or(null_mut(), |c| c.raw());

        let att_inputs: Vec<sys::wp_attachment_input_t> = opts
            .attachments
            .iter()
            .map(|a| sys::wp_attachment_input_t {
                path: str_view(a.path.as_deref().unwrap_or("")),
                name: str_view(a.name.as_deref().unwrap_or("")),
                mime_type: str_view(a.mime_type.as_deref().unwrap_or("")),
                data: a.data.as_ref().map_or(null(), |b| b.as_ptr()),
                data_len: a.data.as_ref().map_or(0, |b| b.len()),
            })
            .collect();
        if !att_inputs.is_empty() {
            send_opts.attachments = att_inputs.as_ptr();
            send_opts.attachment_count = att_inputs.len();
        }

        let mut op_opts = unsafe {
            let mut m = MaybeUninit::<sys::wp_operation_options_t>::zeroed();
            sys::wp_operation_options_init(m.as_mut_ptr());
            m.assume_init()
        };
        op_opts.cancel_token = send_opts.cancel_token;

        let mut raw: *mut sys::wp_operation_t = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_operation_create(client, &send_opts, &op_opts, &mut raw, err.as_mut_ptr())
        };
        drop(att_inputs);
        if rc != sys::WP_OK || raw.is_null() {
            return Err(err.into_error(rc));
        }
        Ok(Self(Arc::new(OperationInner { raw })))
    }

    fn poll_events(&self, from_seq: u64, max_events: u32) -> Result<(Vec<StreamEvent>, u64, bool)> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut next_seq: u64 = from_seq;
        let mut eof: u8 = 0;
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_operation_poll_events(
                self.0.raw,
                from_seq,
                max_events,
                &mut out,
                &mut next_seq,
                &mut eof,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let raw_json = owned_str_to_string(out);
        let events = parse_events_json(&raw_json);
        Ok((events, next_seq, eof != 0))
    }

    fn wait_events(
        &self,
        from_seq: u64,
        max_events: u32,
        timeout_ms: i64,
        waiter_cancel: Option<&CancelToken>,
    ) -> Result<(Vec<StreamEvent>, u64, bool)> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut next_seq: u64 = from_seq;
        let mut eof: u8 = 0;
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_operation_wait_events(
                self.0.raw,
                from_seq,
                max_events,
                timeout_ms,
                waiter_cancel
                    .map(|c| c.raw())
                    .unwrap_or(std::ptr::null_mut()),
                &mut out,
                &mut next_seq,
                &mut eof,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let raw_json = owned_str_to_string(out);
        let events = parse_events_json(&raw_json);
        Ok((events, next_seq, eof != 0))
    }

    fn snapshot_response(&self) -> Result<Response> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_operation_snapshot_response(self.0.raw, &mut out, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let raw_json = owned_str_to_string(out);
        let mut resp = Response::from_snapshot_json(&raw_json);
        resp.timing = Some(self.timing());
        Ok(resp)
    }

    fn timing(&self) -> TimingSnapshot {
        let mut raw = unsafe { MaybeUninit::<sys::wp_timing_snapshot_t>::zeroed().assume_init() };
        raw.struct_size = std::mem::size_of::<sys::wp_timing_snapshot_t>() as u32;
        unsafe { sys::wp_operation_timing(self.0.raw, &mut raw) };
        TimingSnapshot::from(raw)
    }

    fn check_error(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_operation_error(self.0.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

fn parse_events_json(raw: &str) -> Vec<StreamEvent> {
    let mut out = Vec::new();
    let Some(arr) = json::parse(raw).and_then(|v| v.as_array().map(|s| s.to_vec())) else {
        return out;
    };
    for v in arr {
        let raw_kind = v.get_number("kind").unwrap_or(0.0) as i32;
        let raw_op_state = v.get_number("operation_state").unwrap_or(0.0) as i32;
        let raw_rs = v.get_number("research_status").unwrap_or(0.0) as i32;
        out.push(StreamEvent {
            kind: StreamEventKind::from_raw(raw_kind),
            raw_kind,
            operation_state: OperationState::from_raw(raw_op_state),
            raw_operation_state: raw_op_state,
            part_id: v.get_str("part_id").unwrap_or("").to_owned(),
            text: v.get_str("text").unwrap_or("").to_owned(),
            metadata_json: v.get_str("metadata_json").unwrap_or("").to_owned(),
            research_status: ResearchStatus::from_raw(raw_rs),
        });
    }
    out
}

/// Blocking send/stream operation backed by C99 `wp_operation_t`.
#[derive(Clone)]
pub struct MessageOperation {
    handle: OperationHandle,
}

impl MessageOperation {
    pub(crate) fn create(
        client: *mut sys::wp_client_t,
        prompt: &str,
        opts: &SendOptions,
    ) -> Result<Self> {
        Ok(Self {
            handle: OperationHandle::create(client, prompt, opts)?,
        })
    }

    /// Execute the operation synchronously on the caller thread (zero background threads).
    pub fn start(&self) -> Result<Response> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_operation_run_blocking(self.handle.0.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.handle.snapshot_response()
    }

    pub fn wait_stage(
        &self,
        target: OperationState,
        timeout_ms: i64,
        waiter_cancel: Option<&CancelToken>,
    ) -> Result<OperationState> {
        let mut out_state: sys::wp_operation_state_t = sys::WP_OP_PENDING;
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_operation_wait_stage(
                self.handle.0.raw,
                target.to_raw(),
                timeout_ms,
                waiter_cancel.map_or(null_mut(), |c| c.raw()),
                &mut out_state,
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(OperationState::from_raw(out_state))
    }

    pub fn register_observer(&self) -> Result<u64> {
        let mut id: u64 = 0;
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_operation_register_observer(self.handle.0.raw, &mut id, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(id)
    }

    pub fn unregister_observer(&self, observer_id: u64) {
        unsafe { sys::wp_operation_unregister_observer(self.handle.0.raw, observer_id) };
    }

    pub fn poll_events(
        &self,
        from_seq: u64,
        max_events: u32,
    ) -> Result<(Vec<StreamEvent>, u64, bool)> {
        self.handle.poll_events(from_seq, max_events)
    }

    pub fn wait_events(
        &self,
        from_seq: u64,
        max_events: u32,
        timeout_ms: i64,
        waiter_cancel: Option<&CancelToken>,
    ) -> Result<(Vec<StreamEvent>, u64, bool)> {
        self.handle
            .wait_events(from_seq, max_events, timeout_ms, waiter_cancel)
    }

    pub fn ack_events(&self, observer_id: u64, seq: u64) -> Result<()> {
        let rc = unsafe { sys::wp_operation_ack_events(self.handle.0.raw, observer_id, seq) };
        if rc != sys::WP_OK {
            let err = ErrorGuard::new();
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn snapshot_response(&self) -> Result<Response> {
        self.handle.snapshot_response()
    }

    pub fn cancel(&self) {
        unsafe { sys::wp_operation_cancel(self.handle.0.raw) };
    }

    pub fn state(&self) -> OperationState {
        OperationState::from_raw(unsafe { sys::wp_operation_state(self.handle.0.raw) })
    }

    pub fn is_done(&self) -> bool {
        unsafe { sys::wp_operation_is_done(self.handle.0.raw) != 0 }
    }

    pub fn timing(&self) -> TimingSnapshot {
        self.handle.timing()
    }

    pub fn error(&self) -> Result<()> {
        self.handle.check_error()
    }
}

struct NotifyState {
    notified: bool,
    waker: Option<Waker>,
}

unsafe extern "C" fn op_notify_trampoline(
    _op: *mut sys::wp_operation_t,
    _state: sys::wp_operation_state_t,
    _latest_seq: u64,
    userdata: *mut c_void,
) {
    if userdata.is_null() {
        return;
    }
    let state = &*(userdata as *const Mutex<NotifyState>);
    let waker = {
        let mut guard = state.lock().unwrap_or_else(|e| e.into_inner());
        guard.notified = true;
        guard.waker.take()
    };
    if let Some(w) = waker {
        w.wake();
    }
}

struct WaitNotify {
    state: Arc<Mutex<NotifyState>>,
}

impl Future for WaitNotify {
    type Output = ();

    fn poll(self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<()> {
        let mut guard = self.state.lock().unwrap_or_else(|e| e.into_inner());
        if guard.notified {
            guard.notified = false;
            return Poll::Ready(());
        }
        match &mut guard.waker {
            Some(existing) if existing.will_wake(cx.waker()) => {}
            slot => *slot = Some(cx.waker().clone()),
        }
        Poll::Pending
    }
}

/// Non-blocking A2 streaming operation backed by C99 `wp_operation_t` + `Reactor`.
pub struct AsyncMessageOperation {
    handle: OperationHandle,
    reactor: Reactor,
    observer_id: u64,
    sub_id: u64,
    notify: Arc<Mutex<NotifyState>>,
    raw_notify_ptr: *const Mutex<NotifyState>,
    started: bool,
}

unsafe impl Send for AsyncMessageOperation {}
unsafe impl Sync for AsyncMessageOperation {}

impl Drop for AsyncMessageOperation {
    fn drop(&mut self) {
        if self.sub_id != 0 {
            unsafe { sys::wp_operation_unsubscribe_notify(self.handle.0.raw, self.sub_id) };
            self.sub_id = 0;
        }
        if !self.raw_notify_ptr.is_null() {
            unsafe { drop(Arc::from_raw(self.raw_notify_ptr)) };
            self.raw_notify_ptr = null();
        }
        if self.observer_id != 0 {
            unsafe { sys::wp_operation_unregister_observer(self.handle.0.raw, self.observer_id) };
            self.observer_id = 0;
        }
    }
}

impl AsyncMessageOperation {
    pub(crate) fn create(
        client: *mut sys::wp_client_t,
        reactor: Reactor,
        prompt: &str,
        opts: &SendOptions,
    ) -> Result<Self> {
        let handle = OperationHandle::create(client, prompt, opts)?;
        let mut observer_id: u64 = 0;
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_operation_register_observer(handle.0.raw, &mut observer_id, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }

        let notify = Arc::new(Mutex::new(NotifyState {
            notified: false,
            waker: None,
        }));
        let raw_ptr = Arc::into_raw(Arc::clone(&notify));
        let mut sub_id: u64 = 0;
        let rc_sub = unsafe {
            sys::wp_operation_subscribe_notify(
                handle.0.raw,
                Some(op_notify_trampoline),
                raw_ptr as *mut c_void,
                &mut sub_id,
                err.as_mut_ptr(),
            )
        };
        if rc_sub != sys::WP_OK {
            unsafe {
                drop(Arc::from_raw(raw_ptr));
                sys::wp_operation_unregister_observer(handle.0.raw, observer_id);
            }
            return Err(err.into_error(rc_sub));
        }

        Ok(Self {
            handle,
            reactor,
            observer_id,
            sub_id,
            notify,
            raw_notify_ptr: raw_ptr,
            started: false,
        })
    }

    /// Start the operation on its bound A2 [`Reactor`] (zero OS threads per stream).
    pub fn start(&mut self) -> Result<()> {
        if self.started {
            return Ok(());
        }
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_operation_start(self.handle.0.raw, self.reactor.raw(), err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        self.started = true;
        Ok(())
    }

    /// Await the next batch of buffered stream events; returns `Ok(None)` cleanly at EOF.
    pub async fn next_batch(
        &mut self,
        from_seq: &mut u64,
        max_events: u32,
    ) -> Result<Option<Vec<StreamEvent>>> {
        if !self.started {
            self.start()?;
        }
        loop {
            let (events, next_seq, eof) = self.handle.poll_events(*from_seq, max_events)?;
            if !events.is_empty() {
                if next_seq > *from_seq {
                    *from_seq = next_seq;
                    let _ = unsafe {
                        sys::wp_operation_ack_events(self.handle.0.raw, self.observer_id, *from_seq)
                    };
                }
                return Ok(Some(events));
            }
            if eof || self.is_done() {
                self.handle.check_error()?;
                return Ok(None);
            }
            {
                let mut guard = self.notify.lock().unwrap_or_else(|e| e.into_inner());
                guard.notified = false;
            }
            let (events2, next_seq2, eof2) = self.handle.poll_events(*from_seq, max_events)?;
            if !events2.is_empty() {
                if next_seq2 > *from_seq {
                    *from_seq = next_seq2;
                    let _ = unsafe {
                        sys::wp_operation_ack_events(self.handle.0.raw, self.observer_id, *from_seq)
                    };
                }
                return Ok(Some(events2));
            }
            if eof2 || self.is_done() {
                self.handle.check_error()?;
                return Ok(None);
            }
            WaitNotify {
                state: Arc::clone(&self.notify),
            }
            .await;
        }
    }

    /// Start if needed, drain all stream events to completion, and return the final [`Response`].
    pub async fn collect(mut self) -> Result<Response> {
        let mut seq = 0u64;
        let mut history = Vec::new();
        while let Some(batch) = self.next_batch(&mut seq, 64).await? {
            history.extend(batch);
        }
        let mut resp = self.handle.snapshot_response()?;
        resp.events = history;
        Ok(resp)
    }

    pub fn cancel(&self) {
        unsafe { sys::wp_operation_cancel(self.handle.0.raw) };
    }

    pub fn state(&self) -> OperationState {
        OperationState::from_raw(unsafe { sys::wp_operation_state(self.handle.0.raw) })
    }

    pub fn is_done(&self) -> bool {
        unsafe { sys::wp_operation_is_done(self.handle.0.raw) != 0 }
    }

    pub fn timing(&self) -> TimingSnapshot {
        self.handle.timing()
    }
}
