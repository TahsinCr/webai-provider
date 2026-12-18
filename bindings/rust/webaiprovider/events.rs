//! Lightweight zero-dependency EventBus inspired by `flowevent`.

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::{Arc, Mutex, Weak};
use std::time::{SystemTime, UNIX_EPOCH};

/// Policy controlling how subscriber panics are handled during publish.
#[derive(Debug, Copy, Clone, Default, PartialEq, Eq)]
pub enum ErrorPolicy {
    #[default]
    Isolate,
    Propagate,
}

/// Event envelope delivered to subscribers.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EventEnvelope {
    pub name: String,
    pub sequence: u64,
    pub timestamp_ms: u64,
    pub operation_id: Option<String>,
    pub resource_id: Option<String>,
    pub payload: String,
}

impl EventEnvelope {
    pub fn new(
        name: impl Into<String>,
        operation_id: Option<String>,
        resource_id: Option<String>,
        payload: impl Into<String>,
    ) -> Self {
        let timestamp_ms = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_millis() as u64)
            .unwrap_or(0);
        Self {
            name: name.into(),
            sequence: 0,
            timestamp_ms,
            operation_id,
            resource_id,
            payload: payload.into(),
        }
    }
}

/// Pattern matcher for event names (`"*"`, `"chat.*"`, or exact name).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum EventFilter {
    All,
    Exact(String),
    Prefix(String),
}

impl EventFilter {
    pub fn from_pattern(pattern: &str) -> Self {
        let trimmed = pattern.trim();
        if trimmed.is_empty() || trimmed == "*" {
            Self::All
        } else if let Some(prefix) = trimmed.strip_suffix('*') {
            Self::Prefix(prefix.to_owned())
        } else {
            Self::Exact(trimmed.to_owned())
        }
    }

    pub fn matches(&self, name: &str) -> bool {
        match self {
            Self::All => true,
            Self::Exact(expected) => name == expected,
            Self::Prefix(prefix) => name.starts_with(prefix),
        }
    }
}

type PersistentHandler = Arc<dyn Fn(&EventEnvelope) + Send + Sync>;
type OnceHandler = Box<dyn FnOnce(&EventEnvelope) + Send>;

enum Handler {
    Persistent(PersistentHandler),
    Once(Option<OnceHandler>),
}

struct Entry {
    id: u64,
    filter: EventFilter,
    handler: Handler,
}

struct BusState {
    closed: bool,
    next_id: u64,
    next_seq: u64,
    entries: Vec<Entry>,
}

struct EventBusInner {
    policy: ErrorPolicy,
    state: Mutex<BusState>,
}

/// RAII handle representing an active event subscription.
pub struct Subscription {
    bus: Weak<EventBusInner>,
    id: u64,
    detached: bool,
}

impl Subscription {
    /// Remove this subscription immediately.
    pub fn unsubscribe(&self) {
        if let Some(bus) = self.bus.upgrade() {
            let mut guard = bus.state.lock().unwrap_or_else(|e| e.into_inner());
            guard.entries.retain(|entry| entry.id != self.id);
        }
    }

    /// Keep the subscription alive after this handle is dropped.
    pub fn detach(mut self) {
        self.detached = true;
    }
}

impl Drop for Subscription {
    fn drop(&mut self) {
        if !self.detached {
            self.unsubscribe();
        }
    }
}

/// Thread-safe, zero-dependency event bus mirroring `flowevent`.
#[derive(Clone)]
pub struct EventBus {
    inner: Arc<EventBusInner>,
}

impl Default for EventBus {
    fn default() -> Self {
        Self::new()
    }
}

impl EventBus {
    pub fn new() -> Self {
        Self::with_policy(ErrorPolicy::Isolate)
    }

    pub fn with_policy(policy: ErrorPolicy) -> Self {
        Self {
            inner: Arc::new(EventBusInner {
                policy,
                state: Mutex::new(BusState {
                    closed: false,
                    next_id: 1,
                    next_seq: 1,
                    entries: Vec::new(),
                }),
            }),
        }
    }

    pub fn subscribe<F>(&self, pattern: &str, handler: F) -> Subscription
    where
        F: Fn(&EventEnvelope) + Send + Sync + 'static,
    {
        let mut guard = self.inner.state.lock().unwrap_or_else(|e| e.into_inner());
        let id = guard.next_id;
        guard.next_id += 1;
        if !guard.closed {
            guard.entries.push(Entry {
                id,
                filter: EventFilter::from_pattern(pattern),
                handler: Handler::Persistent(Arc::new(handler)),
            });
        }
        Subscription {
            bus: Arc::downgrade(&self.inner),
            id,
            detached: false,
        }
    }

    pub fn once<F>(&self, pattern: &str, handler: F) -> Subscription
    where
        F: FnOnce(&EventEnvelope) + Send + 'static,
    {
        let mut guard = self.inner.state.lock().unwrap_or_else(|e| e.into_inner());
        let id = guard.next_id;
        guard.next_id += 1;
        if !guard.closed {
            guard.entries.push(Entry {
                id,
                filter: EventFilter::from_pattern(pattern),
                handler: Handler::Once(Some(Box::new(handler))),
            });
        }
        Subscription {
            bus: Arc::downgrade(&self.inner),
            id,
            detached: false,
        }
    }

    pub fn emit(
        &self,
        name: &str,
        operation_id: Option<&str>,
        resource_id: Option<&str>,
        payload: &str,
    ) {
        self.publish(EventEnvelope::new(
            name,
            operation_id.map(str::to_owned),
            resource_id.map(str::to_owned),
            payload,
        ));
    }

    pub fn publish(&self, mut event: EventEnvelope) {
        let (persistent, once): (Vec<_>, Vec<_>) = {
            let mut guard = self.inner.state.lock().unwrap_or_else(|e| e.into_inner());
            if guard.closed {
                return;
            }
            if event.sequence == 0 {
                event.sequence = guard.next_seq;
                guard.next_seq += 1;
            }
            let mut p = Vec::new();
            let mut o = Vec::new();
            let mut i = 0;
            while i < guard.entries.len() {
                if guard.entries[i].filter.matches(&event.name) {
                    match &mut guard.entries[i].handler {
                        Handler::Persistent(cb) => {
                            p.push(Arc::clone(cb));
                            i += 1;
                        }
                        Handler::Once(slot) => {
                            if let Some(cb) = slot.take() {
                                o.push(cb);
                            }
                            guard.entries.swap_remove(i);
                        }
                    }
                } else {
                    i += 1;
                }
            }
            (p, o)
        };

        for cb in persistent {
            match self.inner.policy {
                ErrorPolicy::Isolate => {
                    let _ = catch_unwind(AssertUnwindSafe(|| cb(&event)));
                }
                ErrorPolicy::Propagate => cb(&event),
            }
        }
        for cb in once {
            match self.inner.policy {
                ErrorPolicy::Isolate => {
                    let _ = catch_unwind(AssertUnwindSafe(|| cb(&event)));
                }
                ErrorPolicy::Propagate => cb(&event),
            }
        }
    }

    pub fn subscriber_count(&self) -> usize {
        let guard = self.inner.state.lock().unwrap_or_else(|e| e.into_inner());
        guard.entries.len()
    }

    pub fn clear(&self) {
        let mut guard = self.inner.state.lock().unwrap_or_else(|e| e.into_inner());
        guard.entries.clear();
    }

    pub fn close(&self) {
        let mut guard = self.inner.state.lock().unwrap_or_else(|e| e.into_inner());
        guard.closed = true;
        guard.entries.clear();
    }

    pub fn is_closed(&self) -> bool {
        let guard = self.inner.state.lock().unwrap_or_else(|e| e.into_inner());
        guard.closed
    }
}
