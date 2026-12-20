//! A2 Reactor handle and zero-dependency `Future` bridge over C99 async entrypoints.

use std::ffi::c_void;
use std::future::Future;
use std::pin::Pin;
use std::ptr::null_mut;
use std::sync::{Arc, Mutex, OnceLock};
use std::task::{Context, Poll, Waker};

use crate::error::{from_raw_error, view_to_string, ErrorGuard, Result, WebAIError};
use crate::{sys, Runtime};

struct ReactorInner {
    raw: *mut sys::wp_reactor_t,
    _runtime: Runtime,
}

unsafe impl Send for ReactorInner {}
unsafe impl Sync for ReactorInner {}

impl Drop for ReactorInner {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_reactor_destroy(self.raw) };
            self.raw = null_mut();
        }
    }
}

/// Thread-safe handle to a C99 non-blocking `wp_reactor_t`.
///
/// By default, [`Reactor::shared`] creates a single process-wide background C reactor
/// thread driving all concurrent async HTTP/WebSocket operations with zero threads per request.
/// Custom executors can supply their own event loop via [`Reactor::from_vtable`].
#[derive(Clone)]
pub struct Reactor {
    inner: Arc<ReactorInner>,
}

static SHARED_REACTOR: OnceLock<Mutex<Option<Reactor>>> = OnceLock::new();

impl Reactor {
    /// Return the lazily initialized process-wide shared C reactor (1 thread total).
    pub fn shared(runtime: &Runtime) -> Result<Self> {
        let cell = SHARED_REACTOR.get_or_init(|| Mutex::new(None));
        let mut guard = cell.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(existing) = guard.as_ref() {
            return Ok(existing.clone());
        }
        let created = Self::new_shared(runtime)?;
        *guard = Some(created.clone());
        Ok(created)
    }

    /// Create a dedicated shared C reactor instance backed by 1 background thread.
    pub fn new_shared(runtime: &Runtime) -> Result<Self> {
        let mut handle: *mut sys::wp_reactor_t = null_mut();
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_reactor_create_shared(runtime.raw(), &mut handle, err.as_mut_ptr()) };
        if rc != sys::WP_OK || handle.is_null() {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            inner: Arc::new(ReactorInner {
                raw: handle,
                _runtime: runtime.clone(),
            }),
        })
    }

    /// Create an external reactor plugged into a host event loop via `wp_reactor_vtable_t`.
    pub fn from_vtable(runtime: &Runtime, vtable: sys::wp_reactor_vtable_t) -> Result<Self> {
        let mut handle: *mut sys::wp_reactor_t = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_reactor_create_external(runtime.raw(), &vtable, &mut handle, err.as_mut_ptr())
        };
        if rc != sys::WP_OK || handle.is_null() {
            return Err(err.into_error(rc));
        }
        Ok(Self {
            inner: Arc::new(ReactorInner {
                raw: handle,
                _runtime: runtime.clone(),
            }),
        })
    }

    /// Return the raw C handle pointer.
    #[inline]
    pub fn raw(&self) -> *mut sys::wp_reactor_t {
        self.inner.raw
    }

    pub fn on_socket(&self, sock: sys::wp_socket_t, events_mask: u32) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_reactor_on_socket(self.inner.raw, sock, events_mask, err.as_mut_ptr())
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn on_timer(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_reactor_on_timer(self.inner.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    pub fn drain_wakeups(&self) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_reactor_drain_wakeups(self.inner.raw, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }
}

struct FutureState<T> {
    outcome: Option<Result<T>>,
    waker: Option<Waker>,
}

/// Zero-dependency `Future` resolved directly by a C99 A2 reactor callback.
pub struct ReactorFuture<T> {
    state: Arc<Mutex<FutureState<T>>>,
}

unsafe impl<T: Send> Send for ReactorFuture<T> {}
impl<T> Unpin for ReactorFuture<T> {}

impl<T> ReactorFuture<T> {
    fn ready_err(err: WebAIError) -> Self {
        Self {
            state: Arc::new(Mutex::new(FutureState {
                outcome: Some(Err(err)),
                waker: None,
            })),
        }
    }

    fn complete(state: Arc<Mutex<FutureState<T>>>, result: Result<T>) {
        let waker = {
            let mut guard = state.lock().unwrap_or_else(|e| e.into_inner());
            if guard.outcome.is_none() {
                guard.outcome = Some(result);
            }
            guard.waker.take()
        };
        if let Some(w) = waker {
            w.wake();
        }
    }
}

impl<T> Future for ReactorFuture<T> {
    type Output = Result<T>;

    fn poll(self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
        let mut guard = self.state.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(outcome) = guard.outcome.take() {
            return Poll::Ready(outcome);
        }
        match &mut guard.waker {
            Some(existing) if existing.will_wake(cx.waker()) => {}
            slot => *slot = Some(cx.waker().clone()),
        }
        Poll::Pending
    }
}

unsafe extern "C" fn status_trampoline(
    status: sys::wp_status_t,
    err: *const sys::wp_error_t,
    userdata: *mut c_void,
) {
    if userdata.is_null() {
        return;
    }
    let state = Arc::from_raw(userdata as *const Mutex<FutureState<()>>);
    let res = if status == sys::WP_OK {
        Ok(())
    } else {
        Err(from_raw_error(status, err))
    };
    ReactorFuture::complete(state, res);
}

unsafe extern "C" fn str_trampoline(
    status: sys::wp_status_t,
    result: sys::wp_str_view_t,
    err: *const sys::wp_error_t,
    userdata: *mut c_void,
) {
    if userdata.is_null() {
        return;
    }
    let state = Arc::from_raw(userdata as *const Mutex<FutureState<String>>);
    let res = if status == sys::WP_OK {
        Ok(view_to_string(result))
    } else {
        Err(from_raw_error(status, err))
    };
    ReactorFuture::complete(state, res);
}

unsafe extern "C" fn bytes_trampoline(
    status: sys::wp_status_t,
    bytes: sys::wp_bytes_view_t,
    mime: sys::wp_str_view_t,
    err: *const sys::wp_error_t,
    userdata: *mut c_void,
) {
    if userdata.is_null() {
        return;
    }
    let state = Arc::from_raw(userdata as *const Mutex<FutureState<(Vec<u8>, String)>>);
    let res = if status == sys::WP_OK {
        let data = if bytes.data.is_null() || bytes.len == 0 {
            Vec::new()
        } else {
            std::slice::from_raw_parts(bytes.data, bytes.len).to_vec()
        };
        Ok((data, view_to_string(mime)))
    } else {
        Err(from_raw_error(status, err))
    };
    ReactorFuture::complete(state, res);
}

/// Wrapper keeping a raw `*mut wp_audio_stream_t` Send across the reactor boundary.
pub struct RawAudioStreamPtr(pub *mut sys::wp_audio_stream_t);
unsafe impl Send for RawAudioStreamPtr {}

unsafe extern "C" fn audio_stream_trampoline(
    status: sys::wp_status_t,
    stream: *mut sys::wp_audio_stream_t,
    err: *const sys::wp_error_t,
    userdata: *mut c_void,
) {
    if userdata.is_null() {
        return;
    }
    let state = Arc::from_raw(userdata as *const Mutex<FutureState<RawAudioStreamPtr>>);
    let res = if status == sys::WP_OK {
        Ok(RawAudioStreamPtr(stream))
    } else {
        Err(from_raw_error(status, err))
    };
    ReactorFuture::complete(state, res);
}

#[allow(dead_code)]
pub(crate) fn submit_status<F>(call: F) -> ReactorFuture<()>
where
    F: FnOnce(sys::wp_async_status_cb, *mut c_void, *mut sys::wp_error_t) -> sys::wp_status_t,
{
    let state = Arc::new(Mutex::new(FutureState {
        outcome: None,
        waker: None,
    }));
    let raw = Arc::into_raw(Arc::clone(&state)) as *mut c_void;
    let mut err = ErrorGuard::new();
    let rc = call(Some(status_trampoline), raw, err.as_mut_ptr());
    if rc != sys::WP_OK {
        unsafe { drop(Arc::from_raw(raw as *const Mutex<FutureState<()>>)) };
        return ReactorFuture::ready_err(err.into_error(rc));
    }
    ReactorFuture { state }
}

#[allow(dead_code)]
pub(crate) fn submit_str<F>(call: F) -> ReactorFuture<String>
where
    F: FnOnce(sys::wp_async_str_cb, *mut c_void, *mut sys::wp_error_t) -> sys::wp_status_t,
{
    let state = Arc::new(Mutex::new(FutureState {
        outcome: None,
        waker: None,
    }));
    let raw = Arc::into_raw(Arc::clone(&state)) as *mut c_void;
    let mut err = ErrorGuard::new();
    let rc = call(Some(str_trampoline), raw, err.as_mut_ptr());
    if rc != sys::WP_OK {
        unsafe { drop(Arc::from_raw(raw as *const Mutex<FutureState<String>>)) };
        return ReactorFuture::ready_err(err.into_error(rc));
    }
    ReactorFuture { state }
}

#[allow(dead_code)]
pub(crate) fn submit_bytes<F>(call: F) -> ReactorFuture<(Vec<u8>, String)>
where
    F: FnOnce(sys::wp_async_bytes_cb, *mut c_void, *mut sys::wp_error_t) -> sys::wp_status_t,
{
    let state = Arc::new(Mutex::new(FutureState {
        outcome: None,
        waker: None,
    }));
    let raw = Arc::into_raw(Arc::clone(&state)) as *mut c_void;
    let mut err = ErrorGuard::new();
    let rc = call(Some(bytes_trampoline), raw, err.as_mut_ptr());
    if rc != sys::WP_OK {
        unsafe {
            drop(Arc::from_raw(
                raw as *const Mutex<FutureState<(Vec<u8>, String)>>,
            ))
        };
        return ReactorFuture::ready_err(err.into_error(rc));
    }
    ReactorFuture { state }
}

#[allow(dead_code)]
pub(crate) fn submit_audio_stream<F>(call: F) -> ReactorFuture<RawAudioStreamPtr>
where
    F: FnOnce(sys::wp_async_audio_stream_cb, *mut c_void, *mut sys::wp_error_t) -> sys::wp_status_t,
{
    let state = Arc::new(Mutex::new(FutureState {
        outcome: None,
        waker: None,
    }));
    let raw = Arc::into_raw(Arc::clone(&state)) as *mut c_void;
    let mut err = ErrorGuard::new();
    let rc = call(Some(audio_stream_trampoline), raw, err.as_mut_ptr());
    if rc != sys::WP_OK {
        unsafe {
            drop(Arc::from_raw(
                raw as *const Mutex<FutureState<RawAudioStreamPtr>>,
            ))
        };
        return ReactorFuture::ready_err(err.into_error(rc));
    }
    ReactorFuture { state }
}
