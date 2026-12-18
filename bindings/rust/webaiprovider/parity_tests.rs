use crate::*;

fn event(kind: i32, id: &str, text: &str) -> StreamEvent {
    StreamEvent {
        kind: StreamEventKind::from_raw(kind),
        raw_kind: kind,
        operation_state: OperationState::Streaming,
        raw_operation_state: sys::WP_OP_STREAMING,
        part_id: id.into(),
        text: text.into(),
        metadata_json: String::new(),
        research_status: ResearchStatus::Running,
    }
}

#[test]
fn multipart_replacement_preserves_order_channels_and_history() {
    let events = vec![
        event(5, "a", ""),
        event(6, "b", "old"),
        event(6, "a", "one"),
        event(2, "b", "reason"),
        event(7, "b", "two"),
        event(8, "b", "duplicate"),
        event(8, "c", "three"),
        event(17, "", "done"),
    ];
    let response = Response::from_events(events.clone(), None);
    assert_eq!(response.text, "one\ntwo\nthree");
    assert_eq!(response.thinking, "reason");
    assert_eq!(response.events, events);
    assert_eq!(
        Response::from_events(
            vec![event(6, "", "a"), event(7, "", "b"), event(6, "", "c")],
            None
        )
        .text,
        "bc"
    );
}

use std::future::Future;
use std::sync::{
    atomic::{AtomicUsize, Ordering},
    mpsc, Arc,
};
use std::task::{Context, Poll, Wake, Waker};
use std::{thread, time::Duration};

struct Unpark(thread::Thread);
impl Wake for Unpark {
    fn wake(self: Arc<Self>) {
        self.0.unpark();
    }
}

fn run<T>(future: impl Future<Output = T>) -> T {
    let waker = Waker::from(Arc::new(Unpark(thread::current())));
    let mut future = Box::pin(future);
    let deadline = std::time::Instant::now() + Duration::from_secs(4);
    loop {
        if let Poll::Ready(output) = future.as_mut().poll(&mut Context::from_waker(&waker)) {
            return output;
        }
        assert!(std::time::Instant::now() < deadline, "operation stalled");
        thread::park_timeout(Duration::from_millis(100));
    }
}

#[test]
fn blocking_send_is_lazy_shared_and_reentrant_safe() {
    let calls = AtomicUsize::new(0);
    let caller = thread::current().id();
    let op = MessageOperation::new(
        "hi".into(),
        None,
        Box::new(|text, _, emit| {
            assert_eq!(thread::current().id(), caller);
            calls.fetch_add(1, Ordering::SeqCst);
            emit(event(6, "a", &text.prompt));
            Ok(TimingSnapshot::default())
        }),
    )
    .unwrap();
    assert_eq!(op.state(), OperationState::Pending);
    let copy = op.clone();
    let response = op
        .stream(|_| {
            assert_eq!(copy.wait().unwrap_err().kind, ErrorKind::InvalidState);
        })
        .unwrap();
    assert!(Arc::ptr_eq(&response, &copy.start().unwrap()));
    let mut replay = String::new();
    op.stream(|ev| replay.push_str(&ev.text)).unwrap();
    assert_eq!(replay, "hi");
    copy.cancel();
    assert_eq!(op.state(), OperationState::Completed);
    assert_eq!(calls.load(Ordering::SeqCst), 1);
}

#[test]
fn async_stage_before_completion_and_independent_waiters() {
    let (send, recv) = mpsc::channel();
    let op = AsyncMessageOperation::new(
        MessageOperation::new(
            "hi".into(),
            None,
            Box::new(move |text, _, emit| {
                emit(event(6, "a", &text.prompt));
                recv.recv_timeout(Duration::from_secs(3)).unwrap();
                emit(event(6, "a", "!"));
                Ok(TimingSnapshot::default())
            }),
        )
        .unwrap(),
    );
    let waker = Waker::from(Arc::new(Unpark(thread::current())));
    let mut detached = Box::pin(op.wait());
    assert!(detached
        .as_mut()
        .poll(&mut Context::from_waker(&waker))
        .is_pending());
    drop(detached);
    let stage = run(op.wait_for(StreamEventKind::OutputDelta))
        .unwrap()
        .unwrap();
    assert_eq!(stage.text, "hi");
    assert_eq!(op.state(), OperationState::Streaming);
    send.send(()).unwrap();
    let result = run(op.wait()).unwrap();
    assert_eq!(result.text, "hi!");
    assert!(Arc::ptr_eq(&run(op.start()).unwrap(), &result));
    let mut cursor = op.stream();
    for expected in &result.events {
        assert_eq!(&run(cursor.next()).unwrap().unwrap(), expected);
    }
    assert!(run(cursor.next()).is_none());
}

#[test]
fn cancellation_is_terminal_and_does_not_cancel_parent() {
    let parent = CancelToken::new().unwrap();
    let op = MessageOperation::new(
        "skip".into(),
        Some(&parent),
        Box::new(|_, _, _| panic!("sent")),
    )
    .unwrap();
    op.cancel();
    assert_eq!(op.wait().unwrap_err().kind, ErrorKind::Cancelled);
    assert!(!parent.is_cancelled());
    let (send, recv) = mpsc::channel();
    let op = AsyncMessageOperation::new(
        MessageOperation::new(
            "cancel".into(),
            None,
            Box::new(move |_, token, emit| {
                emit(event(6, "", "first"));
                recv.recv_timeout(Duration::from_secs(3)).unwrap();
                assert!(token.is_cancelled());
                Ok(TimingSnapshot::default())
            }),
        )
        .unwrap(),
    );
    let mut stream = op.stream();
    assert!(run(stream.next()).unwrap().is_ok());
    op.cancel();
    send.send(()).unwrap();
    assert_eq!(
        run(stream.next()).unwrap().unwrap_err().kind,
        ErrorKind::Cancelled
    );
    assert!(run(stream.next()).is_none());
    assert_eq!(run(op.wait()).unwrap_err().kind, ErrorKind::Cancelled);
}

#[test]
fn failed_stream_keeps_history_and_typed_error() {
    let op = AsyncMessageOperation::new(
        MessageOperation::new(
            "fail".into(),
            None,
            Box::new(|_, _, emit| {
                emit(event(6, "", "partial"));
                let mut error =
                    crate::operation::local_error(sys::WP_ERR_STREAM, "stream_error", "broken");
                error.retry_after_ms = Some(41);
                Err(error)
            }),
        )
        .unwrap(),
    );
    let err = run(op.wait()).unwrap_err();
    assert_eq!(err.retry_after_ms, Some(41));
    assert_eq!(op.state(), OperationState::Failed);
    let mut events = op.stream();
    assert_eq!(run(events.next()).unwrap().unwrap().text, "partial");
    assert_eq!(run(events.next()).unwrap().unwrap_err(), err);
    assert!(run(events.next()).is_none());
}

#[test]
fn history_normalizes_messages_and_follows_only_the_active_branch() {
    let history = Responses::from_json(r#"{"current_node":"b","mapping":{
        "b":{"parent":"a","message":{"id":"r","author":{"role":"assistant"},"content":{"parts":["yes"]}}},
        "a":{"parent":"b","message":{"id":"u","author":{"role":"user"},"content":{"parts":["hi"]}}},
        "other":{"message":{"id":"hidden","author":{"role":"assistant"}}}
    }}"#).unwrap();
    assert_eq!(history.messages.len(), 2);
    assert_eq!(history.get("u").unwrap().text, "hi");
    assert_eq!(history.list().next().unwrap().text, "yes");
    let flat = Responses::from_json(
        r#"{"messages":[{"uuid":"x","sender":"human","content":[{"text":"abc"}]}]}"#,
    )
    .unwrap();
    assert_eq!(flat.get("x").unwrap().text, "abc");
    assert_eq!(flat.list().count(), 0);
    assert!(Responses::from_json("bad").is_err());
    let deeply_nested = format!("{{\"messages\":{}0{}}}", "[".repeat(180), "]".repeat(180));
    assert!(Responses::from_json(&deeply_nested).is_err());
    let mut e = event(6, "a", "ok");
    e.metadata_json = r#"{"message_id":"out","user_message_id":"in"}"#.into();
    let answer = Response::from_events(vec![e], None);
    assert_eq!(answer.message_id().as_deref(), Some("out"));
    assert_eq!(answer.user_message_id().as_deref(), Some("in"));
}

#[test]
fn paging_enforces_bounds_and_rejects_cycles() {
    use crate::resources::Pager;
    assert!(Pager::<u8>::new(0).request().is_none());
    let mut pager = Pager::new(2);
    assert_eq!(pager.request(), Some((None, 2)));
    assert!(pager.push(vec![1], Some("b".into())).unwrap());
    assert_eq!(pager.request(), Some((Some("b"), 1)));
    assert!(!pager.push(vec![2, 3], Some("b".into())).unwrap());
    assert_eq!(pager.items, vec![1, 2]);
    let mut cyclic = Pager::<u8>::new(200);
    assert_eq!(cyclic.request(), Some((None, 50)));
    assert!(cyclic.push(vec![], Some("next".into())).unwrap());
    assert_eq!(
        cyclic.push(vec![], Some("next".into())).unwrap_err().code,
        "invalid_cursor"
    );
}

#[test]
fn typed_parts_and_terminal_state() {
    let mut end = event(17, "", "failed");
    end.operation_state = OperationState::Failed;
    let op = MessageOperation::new(
        "x".into(),
        None,
        Box::new(move |_, _, emit| {
            emit(end);
            Ok(TimingSnapshot::default())
        }),
    )
    .unwrap();
    assert_eq!(op.wait().unwrap_err().kind, ErrorKind::Stream);
    assert_eq!(op.state(), OperationState::Failed);
    let response = Response::from_events(
        vec![
            event(5, "same", "begin"),
            event(16, "tool", "lookup"),
            event(2, "same", "thought"),
            event(7, "same", "replaced"),
        ],
        None,
    );
    let parts = response.parts();
    assert!(matches!(&parts[0],ResponsePart::Text{id:"same",text} if text=="replaced"));
    assert!(matches!(&parts[1],ResponsePart::Tool(ev) if ev.text=="lookup"));
    assert!(matches!(&parts[2],ResponsePart::Thinking{id:"same",text} if text=="thought"));
}

#[test]
fn last_async_owner_cancels_worker_and_dropped_waiter_does_not() {
    let (release, resume) = mpsc::channel();
    let (send, recv) = mpsc::channel();
    let op = AsyncMessageOperation::new(
        MessageOperation::new(
            "x".into(),
            None,
            Box::new(move |_, token, emit| {
                emit(event(6, "", "arrived"));
                resume.recv_timeout(Duration::from_secs(3)).unwrap();
                send.send(token.is_cancelled()).unwrap();
                Ok(TimingSnapshot::default())
            }),
        )
        .unwrap(),
    );
    let handle = op.clone();
    assert!(run(op.wait_for(StreamEventKind::OutputDelta))
        .unwrap()
        .is_some());
    drop(op);
    assert_eq!(handle.state(), OperationState::Streaming);
    drop(handle);
    release.send(()).unwrap();
    assert!(recv.recv_timeout(Duration::from_secs(3)).unwrap());
}

#[test]
fn escaped_history_text_preserves_supplementary_unicode() {
    let history =
        Responses::from_json(r#"{"messages":[{"id":"a","text":"\ud83d\ude80"}]}"#).unwrap();
    assert_eq!(history.get("a").unwrap().text, "🚀");
    assert!(Responses::from_json(r#"{"messages":[{"id":"a","text":"\ud83d"}]}"#).is_err());
}

#[derive(Clone, Default)]
struct Recorder(Arc<std::sync::Mutex<Vec<&'static str>>>);
impl Recorder {
    fn push(&self, event: &'static str) {
        self.0.lock().unwrap().push(event);
    }
}
impl OperationHook for Recorder {
    fn before(&self, _: &str) -> Result<()> {
        self.push("before");
        Ok(())
    }
    fn on_event(&self, _: &StreamEvent) -> Result<()> {
        self.push("event");
        Ok(())
    }
    fn on_success(&self, _: &Response) -> Result<()> {
        self.push("success");
        Ok(())
    }
    fn on_cancelled(&self) -> Result<()> {
        self.push("cancelled");
        Ok(())
    }
    fn on_error(&self, _: &WebAIError) -> Result<()> {
        self.push("error");
        Ok(())
    }
    fn on_finally(&self, _: OperationState) -> Result<()> {
        self.push("finally");
        Err(crate::operation::local_error(
            sys::WP_ERR_PROVIDER,
            "observer",
            "fixture",
        ))
    }
}

#[test]
fn scoped_deadline_and_hook_delivery_do_not_duplicate_or_cancel() {
    let hooks = Recorder::default();
    let (tx, rx) = mpsc::channel();
    let input = String::from("borrowed");
    let borrowed = &input;
    let op = MessageOperation::new(
        "x".into(),
        None,
        Box::new(move |_, _, emit| {
            emit(event(6, "a", borrowed));
            rx.recv_timeout(Duration::from_secs(3)).unwrap();
            Ok(TimingSnapshot::default())
        }),
    )
    .unwrap();
    op.add_hook(hooks.clone()).unwrap();
    thread::scope(|scope| {
        assert_eq!(
            op.wait_for(scope, StreamEventKind::OutputDelta, Duration::from_secs(2))
                .unwrap()
                .unwrap()
                .text,
            "borrowed"
        );
        assert_eq!(
            op.wait_for(scope, StreamEventKind::GenerationEnd, Duration::ZERO)
                .unwrap_err()
                .code,
            "stage_timeout"
        );
        assert!(op.add_hook(Recorder::default()).is_err());
        tx.send(()).unwrap();
        assert_eq!(op.wait().unwrap().text, "borrowed");
    });
    assert_eq!(op.hook_errors().len(), 1);
    assert_eq!(
        *hooks.0.lock().unwrap(),
        ["before", "event", "success", "finally"]
    );
}

#[test]
fn callback_cancellation_retains_the_current_event_and_finalizes_once() {
    let hooks = Recorder::default();
    let op = MessageOperation::new(
        "cancel".into(),
        None,
        Box::new(|_, _, emit| {
            assert!(!emit(event(6, "", "visible")));
            Ok(TimingSnapshot::default())
        }),
    )
    .unwrap();
    op.add_hook(hooks.clone()).unwrap();
    let result = op.stream(|_| op.cancel());
    assert_eq!(result.unwrap_err().kind, ErrorKind::Cancelled);
    let mut history = Vec::new();
    op.stream(|e| history.push(e.text.clone())).unwrap_err();
    assert_eq!(history, ["visible"]);
    assert_eq!(
        *hooks.0.lock().unwrap(),
        ["before", "event", "cancelled", "finally"]
    );
}

#[test]
fn async_deadline_detaches_and_before_error_blocks_dispatch() {
    let (tx, rx) = mpsc::channel();
    let op = AsyncMessageOperation::new(
        MessageOperation::new(
            "x".into(),
            None,
            Box::new(move |_, _, emit| {
                rx.recv_timeout(Duration::from_secs(3)).unwrap();
                emit(event(6, "", "next"));
                Ok(TimingSnapshot::default())
            }),
        )
        .unwrap(),
    );
    assert_eq!(
        run(op.wait_for_timeout(StreamEventKind::OutputDelta, Duration::ZERO))
            .unwrap_err()
            .code,
        "stage_timeout"
    );
    tx.send(()).unwrap();
    assert_eq!(run(op.wait()).unwrap().text, "next");

    struct Stop;
    impl OperationHook for Stop {
        fn before(&self, _: &str) -> Result<()> {
            Err(crate::operation::local_error(
                sys::WP_ERR_INVALID_ARG,
                "blocked",
                "blocked",
            ))
        }
    }
    let hooks = Recorder::default();
    let failed = AsyncMessageOperation::new(
        MessageOperation::new("x".into(), None, Box::new(|_, _, _| panic!("sent"))).unwrap(),
    );
    failed.add_hook(hooks.clone()).unwrap();
    failed.add_hook(Stop).unwrap();
    assert_eq!(run(failed.wait()).unwrap_err().code, "blocked");
    assert_eq!(*hooks.0.lock().unwrap(), ["before", "error", "finally"]);
}

#[test]
fn aggregated_chats_merge_project_metadata_and_guard_each_cursor() {
    use crate::resources::aggregate_chats;
    let projects = ProjectPage::from_json(r#"[{"id":"p"},{"id":"q"}]"#.into()).items;
    let chats = aggregate_chats(6, projects.clone(), |scope,cursor,_| {
        let json = match (scope,cursor) {
            (None,_) => r#"{"items":[{"id":"a"},{"id":"shared","title":"top"}]}"#,
            (Some("p"),None) => r#"{"items":[{"id":"shared","title":"p"},{"id":"p1"},{"id":"p1"}],"next_cursor":"next"}"#,
            (Some("p"),_) => r#"[{"id":"p2"}]"#,
            (Some("q"),None) => r#"{"items":[{"id":"q1"}],"next_cursor":"next"}"#,
            _ => r#"[{"id":"q2"}]"#,
        };
        Ok(ChatPage::from_json(json.into()))
    }).unwrap();
    assert_eq!(
        chats.iter().map(|c| c.id.as_str()).collect::<Vec<_>>(),
        ["a", "shared", "p1", "p2", "q1", "q2"]
    );
    assert_eq!(chats[1].project_id.as_deref(), Some("p"));
    assert_eq!(chats[1].title, "p");
    let repeated = aggregate_chats(3, projects.clone(), |_, _, _| {
        Ok(ChatPage::from_json(r#"{"next_cursor":"next"}"#.into()))
    });
    assert_eq!(repeated.unwrap_err().code, "invalid_cursor");
    assert!(
        aggregate_chats(0, projects, |_, _, _| panic!("zero limit issued a request"))
            .unwrap()
            .is_empty()
    );
}

#[test]
fn normalized_details_do_not_fetch_remote_data() {
    let mut files = event(13, "", "");
    files.metadata_json = r#"[{"name":"note","content":"✓"},"opaque"]"#.into();
    let mut info = event(11, "", "");
    info.metadata_json =
        r#"{"sources":[{"title":"site","url":"https://example.test"}],"files":[{"content":""}]}"#
            .into();
    let response = Response::from_events(vec![files, info], None);
    let items = response.artifact_details();
    assert_eq!(items[0].read_text().unwrap(), "✓");
    assert_eq!(items[1].read_bytes().unwrap_err().kind, ErrorKind::Content);
    assert_eq!(items[2].read_bytes().unwrap().len(), 0);
    assert_eq!(response.artifacts.len(), 1);
    assert_eq!(response.source_details()[0].title, "site");
}

#[test]
fn research_wait_observes_only_the_same_session_and_stops_on_approval() {
    use crate::lifecycle::wait_research;
    let start =
        ResearchSession::from_json(r#"{"session_id":"s","conversation_id":"c","status":2}"#.into());
    let interval = Duration::from_millis(1);
    let timeout = Duration::from_secs(2);
    let mut polls = 0;
    let finished = wait_research(start.clone(), interval, timeout, None, |s| {
        assert_eq!((&*s.session_id, &*s.conversation_id), ("s", "c"));
        polls += 1;
        Ok(ResearchSession::from_json(
            if polls == 1 {
                r#"{"status":"running"}"#
            } else {
                r#"{"status":1}"#
            }
            .into(),
        ))
    })
    .unwrap();
    assert_eq!(polls, 2);
    assert_eq!(finished.status, "waiting_for_approval");
    assert!(wait_research(finished, interval, timeout, None, |_| panic!("approval")).is_ok());
    assert_eq!(
        wait_research(start.clone(), interval, Duration::ZERO, None, |_| panic!(
            "late"
        ))
        .unwrap_err()
        .code,
        "research_timeout"
    );
    let token = CancelToken::new().unwrap();
    token.cancel();
    assert_eq!(
        wait_research(start, interval, timeout, Some(&token), |_| panic!(
            "cancelled"
        ))
        .unwrap_err()
        .kind,
        ErrorKind::Cancelled
    );
}

#[test]
fn bounded_stream_applies_backpressure_and_keeps_every_event_in_order() {
    let (send, recv) = mpsc::channel();
    let mut stream = ChatStream::from_sender(
        CancelToken::new(),
        std::num::NonZeroUsize::new(4),
        move |_, emit| {
            for i in 0..50000 {
                if i == 4 {
                    send.send(()).unwrap();
                }
                if !emit(event(6, "a", &i.to_string())) {
                    return Err(crate::operation::local_error(
                        sys::WP_ERR_CANCELLED,
                        "cancelled",
                        "unexpected cancel",
                    ));
                }
            }
            Ok(TimingSnapshot::default())
        },
    );
    recv.recv_timeout(Duration::from_secs(2)).unwrap();
    assert_eq!(stream.buffered_len(), 4);
    run(async {
        for i in 0..50000 {
            assert_eq!(stream.next().await.unwrap().unwrap().text, i.to_string());
            assert!(stream.buffered_len() <= 4);
        }
        assert!(stream.next().await.is_none());
        assert!(stream.timing().is_some());
    });
}

#[test]
fn bounded_stream_drop_and_parent_cancel_release_blocked_sender() {
    for drop_owner in [false, true] {
        let parent = CancelToken::new().unwrap();
        let (ready, rx) = mpsc::channel();
        let (finished, done) = mpsc::channel();
        let stream = ChatStream::from_sender(
            parent.child(),
            std::num::NonZeroUsize::new(1),
            move |_, emit| {
                emit(event(6, "a", "first"));
                ready.send(()).unwrap();
                let accepted = emit(event(6, "b", "second"));
                finished.send(accepted).unwrap();
                Ok(TimingSnapshot::default())
            },
        );
        rx.recv_timeout(Duration::from_secs(2)).unwrap();
        if drop_owner {
            drop(stream);
        } else {
            parent.cancel();
        }
        assert!(!done.recv_timeout(Duration::from_secs(2)).unwrap());
    }
}

#[test]
fn existing_stream_text_collector_keeps_siblings_and_timing() {
    let mut stream = ChatStream::from_sender(CancelToken::new(), None, |_, emit| {
        emit(event(6, "a", "A"));
        emit(event(6, "b", "B"));
        emit(event(7, "b", "C"));
        Ok(TimingSnapshot::default())
    });
    assert_eq!(run(stream.collect_text()).unwrap(), "A\nC");
    assert!(stream.timing().is_some());
}

#[test]
fn async_hook_reentry_fails_without_stalling_the_sender() {
    struct Reentrant(AsyncMessageOperation);
    impl OperationHook for Reentrant {
        fn before(&self, _: &str) -> Result<()> {
            assert_eq!(
                run(self.0.wait()).unwrap_err().kind,
                ErrorKind::InvalidState
            );
            assert_eq!(
                run(self.0.wait_for(StreamEventKind::OutputDelta))
                    .unwrap_err()
                    .kind,
                ErrorKind::InvalidState
            );
            Ok(())
        }
    }
    let op = AsyncMessageOperation::new(
        MessageOperation::new(
            "test".into(),
            None,
            Box::new(|_, _, _| Ok(TimingSnapshot::default())),
        )
        .unwrap(),
    );
    op.add_hook(Reentrant(op.clone())).unwrap();
    run(op.wait()).unwrap();
}

#[test]
fn partial_progress_keeps_session_and_conversation_identifiers() {
    let mut plan = event(14, "", "");
    plan.metadata_json = r#"{"session_id":"s","conversation_id":"c","title":"Plan"}"#.into();
    let mut progress = event(15, "", "");
    progress.metadata_json = r#"{"markdown":"Report"}"#.into();
    progress.research_status = ResearchStatus::Completed;
    let session = Response::from_events(vec![plan, progress], None)
        .research_session()
        .unwrap();
    assert_eq!(
        (
            session.session_id.as_str(),
            session.conversation_id.as_str()
        ),
        ("s", "c")
    );
    assert_eq!(
        (
            session.title.as_str(),
            session.markdown.as_str(),
            session.status.as_str()
        ),
        ("Plan", "Report", "completed")
    );
}

#[test]
fn cancelled_stream_drains_the_accepted_prefix_then_returns_a_typed_error() {
    let parent = CancelToken::new().unwrap();
    let (ready, rx) = mpsc::channel();
    let (complete, done) = mpsc::channel();
    let mut stream = ChatStream::from_sender(
        parent.child(),
        std::num::NonZeroUsize::new(1),
        move |_, emit| {
            emit(event(6, "a", "prefix"));
            ready.send(()).unwrap();
            assert!(!emit(event(6, "b", "cancelled")));
            complete.send(()).unwrap();
            Ok(TimingSnapshot::default())
        },
    );
    rx.recv_timeout(Duration::from_secs(2)).unwrap();
    parent.cancel();
    done.recv_timeout(Duration::from_secs(2)).unwrap();
    assert_eq!(run(stream.next()).unwrap().unwrap().text, "prefix");
    assert_eq!(
        run(stream.next()).unwrap().unwrap_err().kind,
        ErrorKind::Cancelled
    );
    assert!(run(stream.next()).is_none());
}

#[test]
fn mutable_request_routes_and_unregister_preserve_one_send() {
    use std::sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    };
    struct Rewrite;
    impl OperationHook for Rewrite {
        fn before_send(&self, request: &mut OperationContext) -> Result<()> {
            request.prompt.push('!');
            request.model = Some("edited".into());
            request.metadata.insert("step".into(), "1".into());
            Ok(())
        }
    }
    let routes = operation::Routes::default();
    let hook = routes.add_hook(Rewrite);
    let count = Arc::new(AtomicUsize::new(0));
    let seen = count.clone();
    let guard = routes.listen(move |e| {
        if e.raw_kind == 6 {
            seen.fetch_add(1, Ordering::SeqCst);
        }
    });
    let op = MessageOperation::with_context(
        OperationContext {
            prompt: "hello".into(),
            ..Default::default()
        },
        None,
        routes.hooks(),
        Box::new(|request, _, emit| {
            assert_eq!(request.model.as_deref(), Some("edited"));
            let e = event(6, "", &request.prompt);
            operation::route(&routes.listeners(), &e);
            emit(e);
            Ok(TimingSnapshot::default())
        }),
    )
    .unwrap();
    drop(hook);
    assert!(routes.hooks().is_empty());
    assert_eq!(op.wait().unwrap().text, "hello!");
    assert_eq!(op.context().metadata["step"], "1");
    assert_eq!(op.wait().unwrap().text, "hello!");
    assert_eq!(count.load(Ordering::SeqCst), 1);
    drop(guard);
    assert!(routes.listeners().is_empty());
}

#[test]
fn array_turn_history_and_flat_attachment_metadata() {
    let input = format!(
        r#"[[[["c_1","r_1"],null,[["Prompt text"]],[[["rc_1",["Reply text"],{}[[" thought "]]]]]]]]"#,
        "null,".repeat(35)
    );
    let history = Responses::from_json(&input).unwrap();
    assert_eq!(history.get("r_1:user").unwrap().text, "Prompt text");
    assert_eq!(
        history
            .get("r_1:model:thoughts")
            .unwrap()
            .channel
            .as_deref(),
        Some("analysis")
    );
    assert_eq!(history.get("r_1:model").unwrap().text, "Reply text");
    let flat = Responses::from_json(
        r#"{"messages":[{"id":12,"files":[{"file_id":"f","file_type":"text/plain"}]}]}"#,
    )
    .unwrap();
    assert_eq!(
        flat.get("12").unwrap().attachments[0].mime_type,
        "text/plain"
    );
}

#[test]
fn nested_sources_and_markdown_references_are_local_and_unique() {
    let mut info = event(11, "", "");
    info.metadata_json = r#"{"metadata":{"citations":[{"web":{"uri":"https://example.test","title":"Example","cited":false}},{"file_id":"f"},{"url":"https://user@example.test"}]},"files":[{"title":"Picture","width":80,"height":60,"media_type":"image/jpeg"}]}"#.into();
    let response = Response::from_events(
        vec![
            info,
            event(6, "", "[note](sandbox:/mnt/"),
            event(
                6,
                "",
                "data/n.md) [dup](https://example.test) [web](https://site.test)",
            ),
        ],
        None,
    );
    let files = response.artifact_details();
    assert_eq!(files[0].width, Some(80));
    assert_eq!(files[0].mime_type, "image/jpeg");
    assert_eq!(
        files[1].download_url.as_deref(),
        Some("sandbox:/mnt/data/n.md")
    );
    let sources = response.source_details();
    assert_eq!(sources.len(), 3);
    assert_eq!(sources[0].cited, Some(false));
    assert_eq!(sources[1].file_id.as_deref(), Some("f"));
    assert_eq!(sources[2].url, "https://site.test");
}

#[test]
fn row_pages_and_project_resources_follow_python_order() {
    let page = ChatPage::from_json(r#"[null,"next-cur",[["c_123","Gemini Chat"]]]"#.into());
    assert_eq!(page.next_cursor.as_deref(), Some("next-cur"));
    assert_eq!(page.items[0].title, "Gemini Chat");
    let next = ChatPage::from_json(r#"[[null,[["c_456","Nested Gem"]]]]"#.into());
    assert_eq!(next.items[0].id, "c_456");
    let project = ProjectInfo::from_json(r#"{"gizmo":{"id":"p","display":{"name":"Project"}},"docs":[{"uuid":"doc"}],"files":[{"uuid":"doc"},{"assetId":"asset","path":"/local"}]}"#.into());
    assert_eq!(project.name, "Project");
    assert_eq!(
        project
            .resources()
            .iter()
            .map(|item| item.id.as_str())
            .collect::<Vec<_>>(),
        ["doc", "asset"]
    );
}

#[test]
fn scoped_resource_events_allow_reentry_and_unsubscribe() {
    use std::sync::{Arc, Mutex};
    let bus = SdkEvents::default();
    let seen = Arc::new(Mutex::new(Vec::new()));
    let sink = seen.clone();
    let nested = bus.clone();
    let guard = bus.subscribe(
        |ev| ev.resource_id == "p",
        move |ev| {
            sink.lock()
                .unwrap()
                .push((ev.name.to_owned(), ev.related_id.map(str::to_owned)));
            if ev.name == "project.created" {
                nested.publish("local.refresh", "p", None);
            }
        },
    );
    bus.publish("project.created", "p", None);
    bus.publish("project.updated", "other", None);
    bus.publish("project.attachment.added", "p", Some("doc"));
    SdkEvents::stream(&bus.snapshot(), "p", &event(6, "x", "ok"));
    drop(guard);
    bus.publish("project.deleted", "p", None);
    assert_eq!(
        *seen.lock().unwrap(),
        vec![
            ("project.created".into(), None),
            ("local.refresh".into(), None),
            ("project.attachment.added".into(), Some("doc".into())),
            ("output.delta".into(), None)
        ]
    );
}

#[test]
fn before_send_can_replace_the_whole_preparation() {
    struct Replace;
    impl OperationHook for Replace {
        fn before_send(&self, ctx: &mut OperationContext) -> Result<()> {
            *ctx = OperationContext {
                prompt: "replaced".into(),
                model: Some("chosen".into()),
                ..Default::default()
            };
            Ok(())
        }
    }
    let op = MessageOperation::new(
        "old".into(),
        None,
        Box::new(|ctx, _, emit| {
            assert_eq!(ctx.model.as_deref(), Some("chosen"));
            emit(event(6, "", &ctx.prompt));
            Ok(TimingSnapshot::default())
        }),
    )
    .unwrap();
    op.add_hook(Replace).unwrap();
    assert_eq!(op.wait().unwrap().text, "replaced");
}

#[test]
fn generic_file_references_keep_owner_type_and_size() {
    let mut info = event(11, "", "");
    info.metadata_json = r#"{"id":"m","role":"assistant","metadata":{"output_files":[{"metadata":{"native":{"remote_url":"https://files.test/report%20one.txt?x=1","content_type":"text/plain","size":10}}},{"url":"https://files.test/report%20one.txt?x=1"},{"url":"https://user@files.test/no"},{"url":"file:///ignored"},{"url":"https://files.test/unknown","mime_type":"bad","size":-2}]}}"#.into();
    let links = Response::from_events(vec![info], None).file_references();
    assert_eq!(links.len(), 2);
    assert_eq!(links[0].name, "report one.txt");
    assert_eq!(links[0].message_id.as_deref(), Some("m"));
    assert_eq!(links[0].media_type.as_deref(), Some("text/plain"));
    assert_eq!(links[0].size_bytes, Some(10));
    assert_eq!(links[1].media_type, None);
    assert_eq!(links[1].size_bytes, None);
}

#[test]
fn resource_scope_survives_context_replacement() {
    struct Other;
    impl OperationHook for Other {
        fn before_send(&self, ctx: &mut OperationContext) -> Result<()> {
            ctx.resource_id = Some("elsewhere".into());
            Ok(())
        }
    }
    let op = MessageOperation::with_context(
        OperationContext {
            resource_id: Some("original".into()),
            ..Default::default()
        },
        None,
        Vec::new(),
        Box::new(|ctx, _, _| {
            assert_eq!(ctx.resource_id.as_deref(), Some("original"));
            Ok(TimingSnapshot::default())
        }),
    )
    .unwrap();
    op.add_hook(Other).unwrap();
    op.wait().unwrap();
}

#[test]
fn markdown_and_structured_metadata_follow_reference_order() {
    let text = r#"`[code](https://hidden.test)` \[escaped](https://hidden.test)
~~~markdown
[fenced](https://hidden.test)
~~~
```
[hidden](sandbox:/mnt/data/no)
```
[duplicate](https://a.test/x) [A [B] ç](https://site.test/a_(b) "title")
[x\]y](<https://site.test/b\(2\)> 'hint') ![Şekil](sandbox:/mnt/data/g(1).png)
[](sandbox:/mnt/data/%C3%A7%20a.txt?ref=1) [dup](sandbox:/mnt/data/g(1).png)
[skip](sandbox:/mnt/data/%2e%2e/no) [no](sandbox:/mnt/data/%00abc)
[bad](https://user@site.test) [bad](file:///ignored) [bad](https://broken.test/(open)
[end](https://end.test)"#;
    let mut info = event(11, "", "");
    info.metadata_json = r#"{"sources":[{"url":"https://other.test"},{"file_id":"local","name":"second","filename":"first"}],"citations":[{"web":{"uri":"https://a.test/x","title":"  A\u0000B  \n  X "}}],"search_result_groups":[{"entries":[{"href":"https://g.test"}]}],"metadata":{"native":{"sources":[{"url":"https://nested.test"}]},"groundingMetadata":{"groundingChunks":[{"web":{"uri":"https://chunk.test"}}]}},"grounding_chunks":[{"web":{"uri":"https://last.test"}}],"text":{"files":[{"url":"https://f.test/n","name":" X\u0000Y ","size_bytes":null,"size":9}]}}"#.into();
    let (head, rest) = text.split_at(text.find("a_(b)").unwrap() + 3);
    let response = Response::from_events(
        vec![
            event(6, "", "[obsolete](https://old.test)"),
            event(7, "", head),
            event(6, "", rest),
            info,
        ],
        None,
    );
    let sources = response.source_details();
    assert_eq!(
        sources
            .iter()
            .map(|v| v.file_id.as_deref().unwrap_or(&v.url))
            .collect::<Vec<_>>(),
        [
            "https://a.test/x",
            "https://other.test",
            "local",
            "https://g.test",
            "https://nested.test",
            "https://chunk.test",
            "https://last.test",
            "https://site.test/a_(b)",
            "https://site.test/b(2)",
            "https://end.test"
        ]
    );
    assert_eq!(
        [0, 2, 7, 8].map(|i| sources[i].title.as_str()),
        ["AB X", "first", "A [B] ç", "x]y"]
    );
    assert_eq!(
        response
            .artifact_details()
            .iter()
            .map(|v| v.name.as_str())
            .collect::<Vec<_>>(),
        ["Şekil", "ç a.txt"]
    );
    let files = response.file_references();
    assert_eq!(files.len(), 1);
    assert_eq!(files[0].name, "XY");
    assert_eq!(files[0].size_bytes, None);
}

#[test]
fn markdown_caps_unique_results_and_unicode_titles() {
    use std::fmt::Write;
    let mut text = format!("[{}](https://site.test/0)", "😊".repeat(201));
    for i in 0..150 {
        write!(text, "[x](https://site.test/{i})").unwrap();
    }
    let sources = Response::from_events(vec![event(6, "", &text)], None).source_details();
    assert_eq!(sources.len(), 128);
    assert_eq!(sources[0].title, "😊".repeat(200));
    assert_eq!(sources.last().unwrap().url, "https://site.test/127");
}

#[test]
fn malformed_destinations_do_not_hide_later_valid_links() {
    let text = r#"[a](https://[broken/a) [b](http://bad.test:99999) [c](https://site.test/abc "oops) [d](sandbox:/mnt/data/%ZZ) [ok](https://[::1]:8443/doc)"#;
    let r = Response::from_events(vec![event(6, "", text)], None);
    assert_eq!(
        r.source_details()
            .iter()
            .map(|s| s.url.as_str())
            .collect::<Vec<_>>(),
        ["https://[::1]:8443/doc"]
    );
    assert!(r.artifact_details().is_empty());
}
