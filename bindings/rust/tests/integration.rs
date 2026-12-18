use std::ffi::{c_char, c_int, c_void, CString};
use std::ptr::null_mut;

use webaiprovider::{
    abi_version, cookie_policy_info, cookie_policy_validate, lz4_compress, lz4_decompress,
    parse_retry_after_ms, sentinel_fnv1a_utf8, version_string, Account, AsyncChatSendOptions,
    AsyncClient, CancelToken, ChatSendOptions, ChatStream, Client, ClientOptions, JspbDecoder,
    LifecycleState, OperationState, ProviderType, Runtime, SseDecoder, StreamEventKind,
};
use webaiprovider_browser_auth::{
    abi_version as browser_auth_abi_version, extract_cookies_from_profile,
    extract_cookies_from_profile_async, list_profiles_async,
};

extern "C" {
    fn sqlite3_open(filename: *const c_char, pp_db: *mut *mut c_void) -> c_int;
    fn sqlite3_exec(
        db: *mut c_void,
        sql: *const c_char,
        cb: *mut c_void,
        arg: *mut c_void,
        errmsg: *mut *mut c_char,
    ) -> c_int;
    fn sqlite3_close(db: *mut c_void) -> c_int;
}

#[test]
fn abi_primitives_decoders_and_policies() {
    assert_eq!(abi_version(), 2 << 16);
    assert_eq!(
        unsafe { webaiprovider::sys::wp_abi_version() },
        abi_version()
    );
    assert_eq!(version_string(), "3.2.0");
    assert_eq!(
        "gemini".parse::<ProviderType>().unwrap(),
        ProviderType::Gemini
    );
    assert_eq!(ProviderType::ChatGPT.as_str(), "chatgpt");
    assert_eq!(sentinel_fnv1a_utf8("seed-🚀").unwrap(), "91c6ee9b");

    let pol = cookie_policy_info(ProviderType::Gemini).unwrap();
    assert_eq!(pol.origin, "https://gemini.google.com");
    assert!(cookie_policy_validate(
        ProviderType::Gemini,
        &[("__Secure-1PSID", "p"), ("SID", "s")]
    )
    .is_ok());

    let parent = CancelToken::new().unwrap();
    let child = parent.child().unwrap();
    assert!(!child.is_cancelled());
    parent.cancel();
    assert!(child.is_cancelled());

    let mut sse = SseDecoder::new().unwrap();
    assert!(sse
        .feed(b"\xEF\xBB\xBFevent: delta\r", false)
        .unwrap()
        .is_empty());
    let frames = sse.feed(b"\ndata: hello\n\n", true).unwrap();
    assert_eq!(frames.len(), 1);
    assert_eq!(frames[0].event, "delta");
    assert_eq!(frames[0].data, "hello");

    let jspb_raw = std::fs::read(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../fixtures/providers/gemini_stream.jspb"
    ))
    .unwrap();
    let mut jspb = JspbDecoder::new(")]}'\n\n", 8 * 1024 * 1024, true).unwrap();
    let pkts = jspb.feed(&jspb_raw, true).unwrap();
    assert_eq!(pkts.len(), 2);

    assert_eq!(parse_retry_after_ms("4.25", None), Some(4250));
    let compressed = lz4_compress(b"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa").unwrap();
    assert_eq!(
        lz4_decompress(&compressed, 1024).unwrap(),
        b"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    );
}

#[test]
fn all_four_providers_loopback_end_to_end() {
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let port = listener.local_addr().unwrap().port();
    let fixtures_dir = std::path::PathBuf::from(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../fixtures/providers"
    ));
    let gpt_sse = std::fs::read(fixtures_dir.join("chatgpt_stream.sse")).unwrap();
    let claude_sse = std::fs::read(fixtures_dir.join("claude_stream.sse")).unwrap();
    let gem_jspb = std::fs::read(fixtures_dir.join("gemini_stream.jspb")).unwrap();
    let grok_ndjson = std::fs::read(fixtures_dir.join("grok_stream.ndjson")).unwrap();

    let (stop_tx, stop_rx) = std::sync::mpsc::channel::<()>();
    let handle = std::thread::spawn(move || {
        use std::io::{Read, Write};
        let org = "11111111-1111-1111-1111-111111111111";
        while stop_rx.try_recv().is_err() {
            let Ok((mut sock, _)) = listener.accept() else {
                break;
            };
            if stop_rx.try_recv().is_ok() {
                break;
            }
            let mut buf = [0u8; 4096];
            let n = sock.read(&mut buf).unwrap_or(0);
            let req = String::from_utf8_lossy(&buf[..n]);
            let first_line = req.lines().next().unwrap_or("");
            let mut parts = first_line.split_whitespace();
            let method = parts.next().unwrap_or("");
            let path = parts.next().unwrap_or("");

            let (status, ctype, body): (&str, &str, Vec<u8>) = if method == "GET"
                && path == "/api/auth/session"
            {
                (
                    "200 OK",
                    "application/json",
                    br#"{"accessToken":"tok-rs"}"#.to_vec(),
                )
            } else if method == "GET" && path == "/backend-api/models" {
                (
                    "200 OK",
                    "application/json",
                    br#"{"models":[{"slug":"gpt-5"}]}"#.to_vec(),
                )
            } else if method == "POST"
                && path == "/backend-api/sentinel/chat-requirements/prepare"
            {
                (
                    "200 OK",
                    "application/json",
                    br#"{"prepare_token":"prep-rs","proofofwork":{"required":false},"turnstile":{"required":false}}"#.to_vec(),
                )
            } else if method == "POST" && path == "/backend-api/f/conversation" {
                ("200 OK", "text/event-stream", gpt_sse.clone())
            } else if method == "GET" && path == "/api/bootstrap" {
                let s = format!(
                    r#"{{"account":{{"memberships":[{{"organization":{{"uuid":"{org}","capabilities":["chat"]}}}}]}}}}"#
                );
                ("200 OK", "application/json", s.into_bytes())
            } else if method == "GET"
                && path == format!("/api/organizations/{org}/model_selector/chat")
            {
                (
                    "200 OK",
                    "application/json",
                    br#"{"models":[{"id":"claude-sonnet-4-6"}]}"#.to_vec(),
                )
            } else if method == "POST"
                && path == format!("/api/organizations/{org}/chat_conversations")
            {
                (
                    "200 OK",
                    "application/json",
                    br#"{"uuid":"cl-rs-1"}"#.to_vec(),
                )
            } else if method == "POST" && path.ends_with("/completion") {
                ("200 OK", "text/event-stream", claude_sse.clone())
            } else if method == "GET" && path == "/app" {
                (
                    "200 OK",
                    "text/html",
                    br#""SNlM0e":"tok-rs","cfb2h":"bl-rs","FdrFJe":"0""#.to_vec(),
                )
            } else if method == "POST" && path.contains("/StreamGenerate") {
                ("200 OK", "text/plain", gem_jspb.clone())
            } else if method == "GET" && path == "/rest/user-settings" {
                ("200 OK", "application/json", b"{}".to_vec())
            } else if method == "POST" && path == "/rest/modes" {
                (
                    "200 OK",
                    "application/json",
                    br#"{"defaultModeId":"fast","modes":[{"id":"fast","title":"Fast","modelMode":"MODEL_MODE_FAST","availability":{"available":{}}}]}"#.to_vec(),
                )
            } else if method == "POST" && path == "/rest/models" {
                (
                    "200 OK",
                    "application/json",
                    br#"{"models":[{"modelId":"grok-3","modelMode":"MODEL_MODE_FAST","name":"Grok 3"}]}"#.to_vec(),
                )
            } else if method == "POST" && path == "/rest/app-chat/conversations/new" {
                ("200 OK", "application/x-ndjson", grok_ndjson.clone())
            } else {
                ("404 Not Found", "application/json", b"{}".to_vec())
            };
            let hdr = format!(
                "HTTP/1.1 {status}\r\nContent-Type: {ctype}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                body.len()
            );
            let _ = sock.write_all(hdr.as_bytes());
            let _ = sock.write_all(&body);
        }
    });

    let rt = Runtime::new().unwrap();
    let origin = format!("http://127.0.0.1:{port}");
    let cases = [
        (
            ProviderType::ChatGPT,
            vec![("__Secure-next-auth.session-token", "s"), ("oai-did", "d")],
            "gpt-5",
            "Hello native world!",
        ),
        (
            ProviderType::Claude,
            vec![("sessionKey", "sk-ant-sid01-rs")],
            "claude-sonnet-4-6",
            "Hi from Claude!",
        ),
        (
            ProviderType::Gemini,
            vec![("__Secure-1PSID", "psid"), ("SID", "sid")],
            "gemini-2.5-flash",
            "Hello Gemini!",
        ),
        (
            ProviderType::Grok,
            vec![("sso", "sso-v"), ("sso-rw", "rw-v")],
            "grok-3",
            "Answer!",
        ),
    ];

    for (prov, cookies, expected_model, expected_text) in cases {
        let acc = Account::from_cookies(&rt, prov, &cookies).unwrap();
        let mut client = Client::create_with_options(
            &rt,
            &acc,
            &ClientOptions {
                origin_override: Some(origin.clone()),
                allow_private_ips: true,
                verify_tls: false,
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Created);
        client.open().unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Open);
        assert_eq!(client.provider(), Some(prov));
        assert!(client
            .models()
            .list(false)
            .unwrap()
            .contains(expected_model));
        assert!(client.audio().limits().unwrap().contains(prov.as_str()));

        let mut output = String::new();
        let mut completed = false;
        let timing = client
            .chats()
            .send_stream("Hello", &ChatSendOptions::default(), |ev| {
                if ev.kind == StreamEventKind::OutputDelta {
                    output.push_str(&ev.text);
                } else if ev.kind == StreamEventKind::StatusTerminal
                    && ev.operation_state == OperationState::Completed
                {
                    completed = true;
                }
                true
            })
            .unwrap();
        assert!(timing.total_ms >= 0.0);
        assert_eq!(output, expected_text);
        assert!(completed);
        let cancelled = client
            .chats()
            .send_stream("stop", &ChatSendOptions::default(), |ev| {
                ev.kind != StreamEventKind::GenerationEnd
            })
            .unwrap_err();
        assert_eq!(cancelled.kind, webaiprovider::ErrorKind::Cancelled);
        client.close().unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Closed);
    }

    let _ = stop_tx.send(());
    let _ = std::net::TcpStream::connect(format!("127.0.0.1:{port}"));
    handle.join().unwrap();
}

#[test]
fn browser_auth_firefox_sqlite_extraction() {
    assert_eq!(browser_auth_abi_version(), 1);
    let dir = std::env::temp_dir().join("wp_rust_browser_auth_test");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let db_path = dir.join("cookies.sqlite");
    let c_path = CString::new(db_path.to_str().unwrap()).unwrap();
    let sql = CString::new(
        "CREATE TABLE moz_cookies(name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, isSecure INTEGER);\
         INSERT INTO moz_cookies VALUES('sessionKey','sk-rs-ff','.claude.ai','/',1893456000,1);",
    )
    .unwrap();

    unsafe {
        let mut db: *mut c_void = null_mut();
        assert_eq!(sqlite3_open(c_path.as_ptr(), &mut db), 0);
        assert_eq!(
            sqlite3_exec(db, sql.as_ptr(), null_mut(), null_mut(), null_mut()),
            0
        );
        sqlite3_close(db);
    }

    let cookies = extract_cookies_from_profile(
        ProviderType::Claude,
        "firefox",
        db_path.to_str().unwrap(),
        None,
    )
    .unwrap();
    assert_eq!(cookies.len(), 1);
    assert_eq!(cookies[0].name, "sessionKey");
    assert_eq!(cookies[0].value, "sk-rs-ff");
    let _ = std::fs::remove_dir_all(&dir);
}

fn test_block_on<F: std::future::Future>(fut: F) -> F::Output {
    use std::future::Future;
    use std::pin::pin;
    use std::sync::{Arc, Condvar, Mutex};
    use std::task::{Context, Poll, Wake, Waker};

    struct ParkWaker {
        ready: Mutex<bool>,
        cv: Condvar,
    }
    impl Wake for ParkWaker {
        fn wake(self: Arc<Self>) {
            self.wake_by_ref();
        }
        fn wake_by_ref(self: &Arc<Self>) {
            let mut r = self.ready.lock().unwrap();
            *r = true;
            self.cv.notify_one();
        }
    }

    let signal = Arc::new(ParkWaker {
        ready: Mutex::new(false),
        cv: Condvar::new(),
    });
    let waker = Waker::from(Arc::clone(&signal));
    let mut cx = Context::from_waker(&waker);
    let mut pinned = pin!(fut);
    loop {
        if let Poll::Ready(val) = Future::poll(pinned.as_mut(), &mut cx) {
            return val;
        }
        let mut r = signal.ready.lock().unwrap();
        while !*r {
            r = signal.cv.wait(r).unwrap();
        }
        *r = false;
    }
}

fn assert_send<T: Send>() {}
fn assert_send_sync<T: Send + Sync>() {}

#[test]
fn send_sync_bounds_and_cross_thread_move() {
    assert_send_sync::<Runtime>();
    assert_send_sync::<CancelToken>();
    assert_send_sync::<Account>();
    assert_send_sync::<Client>();
    assert_send_sync::<AsyncClient>();
    assert_send::<SseDecoder>();
    assert_send::<JspbDecoder>();
    assert_send::<ChatStream>();

    let rt = std::sync::Arc::new(Runtime::new().unwrap());
    let tok = CancelToken::new().unwrap();
    let rt2 = std::sync::Arc::clone(&rt);
    std::thread::spawn(move || {
        assert!(!rt2.raw().is_null());
        tok.cancel();
        assert!(tok.is_cancelled());
    })
    .join()
    .unwrap();
}

#[test]
fn async_client_streaming_cancellation_and_browser_auth() {
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let port = listener.local_addr().unwrap().port();
    let fixtures_dir = std::path::PathBuf::from(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../fixtures/providers"
    ));
    let gpt_sse = std::fs::read(fixtures_dir.join("chatgpt_stream.sse")).unwrap();

    let (stop_tx, stop_rx) = std::sync::mpsc::channel::<()>();
    let handle = std::thread::spawn(move || {
        use std::io::{Read, Write};
        while stop_rx.try_recv().is_err() {
            let Ok((mut sock, _)) = listener.accept() else {
                break;
            };
            if stop_rx.try_recv().is_ok() {
                break;
            }
            let mut buf = [0u8; 4096];
            let n = sock.read(&mut buf).unwrap_or(0);
            let req = String::from_utf8_lossy(&buf[..n]);
            let first_line = req.lines().next().unwrap_or("");
            if first_line.contains("/api/auth/session") {
                let b = br#"{"accessToken":"tok-async-rs"}"#;
                let _ = sock.write_all(
                    format!(
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                        b.len()
                    )
                    .as_bytes(),
                );
                let _ = sock.write_all(b);
            } else if first_line.contains("/backend-api/models") {
                let b = br#"{"models":[{"slug":"gpt-5"}]}"#;
                let _ = sock.write_all(
                    format!(
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                        b.len()
                    )
                    .as_bytes(),
                );
                let _ = sock.write_all(b);
            } else if first_line.contains("/backend-api/sentinel/chat-requirements/prepare") {
                let b = br#"{"prepare_token":"prep-rs-async","proofofwork":{"required":false},"turnstile":{"required":false}}"#;
                let _ = sock.write_all(
                    format!(
                        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                        b.len()
                    )
                    .as_bytes(),
                );
                let _ = sock.write_all(b);
            } else if first_line.contains("/backend-api/f/conversation") {
                if req.contains("slow-cancel-prompt") {
                    let _ = sock.write_all(
                        b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\ndata: {\"v\":\"part-1\"}\n\n",
                    );
                    let _ = sock.flush();
                    std::thread::sleep(std::time::Duration::from_millis(200));
                } else {
                    let _ = sock.write_all(
                        format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            gpt_sse.len()
                        )
                        .as_bytes(),
                    );
                    let _ = sock.write_all(&gpt_sse);
                }
            }
        }
    });

    let origin = format!("http://127.0.0.1:{port}");
    let rt = Runtime::new().unwrap();
    let acc = Account::from_cookies(
        &rt,
        ProviderType::ChatGPT,
        &[("__Secure-next-auth.session-token", "tok-async")],
    )
    .unwrap();
    let client = AsyncClient::create_with_options(
        &rt,
        &acc,
        &ClientOptions {
            origin_override: Some(origin),
            allow_private_ips: true,
            verify_tls: false,
            ..Default::default()
        },
    )
    .unwrap();

    test_block_on(async {
        client.open().await.unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Open);
        assert!(client.models().list(false).await.unwrap().contains("gpt-5"));
        assert!(client.audio().limits().await.unwrap().contains("chatgpt"));

        let mut stream = client
            .chats()
            .stream("Hello async", &AsyncChatSendOptions::default());
        let mut output = String::new();
        let mut completed = false;
        loop {
            let item = match stream.try_next() {
                Some(item) => item,
                None if stream.timing().is_some() => break,
                None => match stream.next().await {
                    Some(item) => item,
                    None => break,
                },
            };
            let ev = item.unwrap();
            if ev.kind == StreamEventKind::OutputDelta {
                output.push_str(&ev.text);
            } else if ev.kind == StreamEventKind::StatusTerminal
                && ev.operation_state == OperationState::Completed
            {
                completed = true;
            }
        }
        assert_eq!(output, "Hello native world!");
        assert!(completed);
        assert!(stream.timing().is_some());
        assert!(stream.try_next().is_none());
        assert!(stream.next().await.is_none());

        let err = client
            .chats()
            .send_stream("panic", &AsyncChatSendOptions::default(), |_| {
                panic!("callback panic")
            })
            .await
            .unwrap_err();
        assert!(err.message.contains("panicked"));
        let parent = CancelToken::new().unwrap();
        parent.cancel();
        let cancelled = AsyncChatSendOptions {
            cancel_token: Some(parent),
            ..Default::default()
        };
        let err = client
            .chats()
            .stream("cancel", &cancelled)
            .finish()
            .await
            .unwrap_err();
        assert_eq!(err.kind, webaiprovider::ErrorKind::Cancelled);

        // Dropping an inflight slow stream cancels the socket cleanly.
        let slow_stream = client
            .chats()
            .stream("slow-cancel-prompt", &AsyncChatSendOptions::default());
        drop(slow_stream);

        // Async browser-auth functions execute on worker threads cleanly.
        let _profiles = list_profiles_async(Some("firefox")).await.unwrap();
        let dir = std::env::temp_dir().join("wp_rust_async_browser_auth_test");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let db_path = dir.join("cookies.sqlite");
        let c_path = CString::new(db_path.to_str().unwrap()).unwrap();
        let sql = CString::new(
            "CREATE TABLE moz_cookies(name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, isSecure INTEGER);\
             INSERT INTO moz_cookies VALUES('sessionKey','sk-rs-async','.claude.ai','/',1893456000,1);",
        )
        .unwrap();
        unsafe {
            let mut db: *mut c_void = null_mut();
            assert_eq!(sqlite3_open(c_path.as_ptr(), &mut db), 0);
            assert_eq!(
                sqlite3_exec(db, sql.as_ptr(), null_mut(), null_mut(), null_mut()),
                0
            );
            sqlite3_close(db);
        }
        let cookies = extract_cookies_from_profile_async(
            ProviderType::Claude,
            "firefox",
            db_path.to_str().unwrap(),
            None,
        )
        .await
        .unwrap();
        assert_eq!(cookies.len(), 1);
        assert_eq!(cookies[0].value, "sk-rs-async");
        let _ = std::fs::remove_dir_all(&dir);

        // Zero-friction ChatSendOptions -> AsyncChatSendOptions preserves cancel_token & collect_text().
        let parent_cancel = CancelToken::new().unwrap();
        let sync_opts = ChatSendOptions {
            cancel_token: Some(&parent_cancel),
            ..Default::default()
        };
        let async_opts = AsyncChatSendOptions::from(&sync_opts);
        assert!(async_opts.cancel_token.is_some());
        let text = client
            .chats()
            .stream("Hello collect_text", &async_opts)
            .collect_text()
            .await
            .unwrap();
        assert_eq!(text, "Hello native world!");

        client.close().await.unwrap();
        assert_eq!(client.lifecycle_state(), LifecycleState::Closed);
    });

    // Zero-cost conversion between sync Client <-> AsyncClient.
    let async_from_sync = client.into_sync().unwrap().into_async();
    assert_eq!(async_from_sync.lifecycle_state(), LifecycleState::Closed);
    let _back_to_sync: Client = async_from_sync.into_sync().ok().unwrap();

    let _ = stop_tx.send(());
    let _ = std::net::TcpStream::connect(format!("127.0.0.1:{port}"));
    handle.join().unwrap();
}


#[test]
fn high_level_ergonomic_sdk_models_builders_and_stores() {
    use std::collections::BTreeMap;
    use webaiprovider::{
        CredentialStore, FileCredentialStore, MemoryCredentialStore, StoredAccount, ToolKind,
    };

    // 1. CredentialStore (Memory + File with 0o600 atomic write)
    let mem = MemoryCredentialStore::new();
    let mut cookies = BTreeMap::new();
    cookies.insert(
        "__Secure-next-auth.session-token".to_string(),
        "tok-store".to_string(),
    );
    let stored = StoredAccount {
        provider: ProviderType::ChatGPT,
        id: "acc-1".to_string(),
        name: "Primary".to_string(),
        cookies,
    };
    mem.save(&stored).unwrap();
    assert_eq!(
        mem.load(ProviderType::ChatGPT, "acc-1").unwrap(),
        Some(stored.clone())
    );
    assert_eq!(mem.list(Some(ProviderType::ChatGPT)).unwrap().len(), 1);
    assert!(mem.delete(ProviderType::ChatGPT, "acc-1").unwrap());
    assert!(mem.load(ProviderType::ChatGPT, "acc-1").unwrap().is_none());

    let store_dir = std::env::temp_dir().join(format!("wp-rs-store-{}", std::process::id()));
    let store_file = store_dir.join("credentials.json");
    let fstore = FileCredentialStore::new(&store_file);
    fstore.save(&stored).unwrap();
    assert_eq!(
        fstore.load(ProviderType::ChatGPT, "acc-1").unwrap(),
        Some(stored)
    );
    assert!(fstore.delete(ProviderType::ChatGPT, "acc-1").unwrap());
    let _ = std::fs::remove_dir_all(&store_dir);

    // 2. End-to-end fluent builders, ChatHandle, Response, ModelCatalog, Projects CRUD + attachments, download
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let port = listener.local_addr().unwrap().port();
    let fixtures_dir = std::path::PathBuf::from(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../fixtures/providers"
    ));
    let gpt_sse = std::fs::read(fixtures_dir.join("chatgpt_stream.sse")).unwrap();

    let (stop_tx, stop_rx) = std::sync::mpsc::channel::<()>();
    let handle = std::thread::spawn(move || {
        use std::io::{Read, Write};
        let send_resp = |sock: &mut std::net::TcpStream, status: &str, ctype: &str, body: &[u8]| {
            let _ = sock.write_all(
                format!(
                    "HTTP/1.1 {status}\r\nContent-Type: {ctype}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                    body.len()
                )
                .as_bytes(),
            );
            let _ = sock.write_all(body);
        };
        while stop_rx.try_recv().is_err() {
            let Ok((mut sock, _)) = listener.accept() else {
                break;
            };
            if stop_rx.try_recv().is_ok() {
                break;
            }
            let mut buf = [0u8; 4096];
            let n = sock.read(&mut buf).unwrap_or(0);
            let req = String::from_utf8_lossy(&buf[..n]);
            let first = req.lines().next().unwrap_or("");
            if first.starts_with("GET /api/auth/session") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"accessToken":"tok-ergo"}"#,
                );
            } else if first.starts_with("GET /backend-api/models") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"models":[{"slug":"gpt-5","title":"GPT-5"}]}"#,
                );
            } else if first.starts_with("GET /backend-api/conversations") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"items":[{"id":"c-1","title":"Demo Chat"}]}"#,
                );
            } else if first.starts_with("POST /backend-api/sentinel/chat-requirements/prepare") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"prepare_token":"prep-rs-hi","proofofwork":{"required":false},"turnstile":{"required":false}}"#,
                );
            } else if first.starts_with("POST /backend-api/f/conversation") {
                send_resp(&mut sock, "200 OK", "text/event-stream", &gpt_sse);
            } else if first.starts_with("PATCH /backend-api/conversation/c-1") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"success":true}"#,
                );
            } else if first.starts_with("POST /backend-api/projects ") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"resource":{"id":"p-1","name":"Rust Proj","instructions":"Keep fast"}}"#,
                );
            } else if first.starts_with("GET /backend-api/gizmos/p-1 ") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"id":"p-1","name":"Rust Proj","instructions":"Keep fast"}"#,
                );
            } else if first.starts_with("PATCH /backend-api/projects/p-1 ") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"id":"p-1","name":"Renamed Proj","instructions":"Keep fast"}"#,
                );
            } else if first.starts_with("POST /backend-api/projects/p-1/files") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"id":"att-9","name":"spec.md","mime_type":"text/markdown"}"#,
                );
            } else if first.starts_with("GET /backend-api/gizmos/p-1/files") {
                send_resp(
                    &mut sock,
                    "200 OK",
                    "application/json",
                    br#"{"files":[{"id":"att-9","name":"spec.md","mime_type":"text/markdown"}]}"#,
                );
            } else if first.starts_with("DELETE /backend-api/projects/p-1/files/att-9") {
                send_resp(&mut sock, "204 No Content", "application/json", b"");
            } else if first.starts_with("DELETE /backend-api/gizmos/p-1 ") {
                send_resp(&mut sock, "204 No Content", "application/json", b"");
            } else if first.starts_with("GET /backend-api/files/f-1/download") {
                send_resp(&mut sock, "200 OK", "text/plain", b"rust-download-ok");
            } else {
                send_resp(
                    &mut sock,
                    "404 Not Found",
                    "application/json",
                    br#"{"error":"not found"}"#,
                );
            }
        }
    });

    let opts = ClientOptions {
        origin_override: Some(format!("http://127.0.0.1:{port}")),
        allow_private_ips: true,
        verify_tls: false,
        ..Default::default()
    };
    let client = AsyncClient::from_cookies_with_options(
        ProviderType::ChatGPT,
        [
            ("__Secure-next-auth.session-token", "tok"),
            ("oai-did", "did-1"),
        ],
        &opts,
    )
    .unwrap();

    test_block_on(async {
        client.open().await.unwrap();

        let catalog = client.models().catalog(false).await.unwrap();
        assert_eq!(catalog.find("gpt-5").unwrap().title, "GPT-5");
        let audio = client.audio().limits_info().await.unwrap();
        assert_eq!(audio.provider, "chatgpt");
        assert!(audio.default_sample_rate > 0);

        let resp = client
            .chats()
            .send("Hello ergonomic Rust")
            .model("gpt-5")
            .tool(ToolKind::WebSearch)
            .collect()
            .await
            .unwrap();
        assert_eq!(resp.text, "Hello native world!");
        assert_eq!(resp.thinking, "Let me inspect the query.");
        assert!(resp.timing.is_some());

        let page = client.chats().list_chats(None, 20).await.unwrap();
        assert_eq!(page.items[0].id, "c-1");
        let chat = client.chats().chat("c-1");
        let edited = chat.edit("m-1", "Revised").collect().await.unwrap();
        assert_eq!(edited.text, "Hello native world!");
        let retried = chat.retry("m-2").collect().await.unwrap();
        assert_eq!(retried.text, "Hello native world!");
        let dl = chat
            .download_resource("/backend-api/files/f-1/download")
            .await
            .unwrap();
        assert_eq!(dl.bytes, b"rust-download-ok");

        let proj = client
            .projects()
            .create("Rust Proj", "Keep fast")
            .await
            .unwrap();
        assert_eq!(proj.id, "p-1");
        assert_eq!(client.projects().get("p-1").await.unwrap().name, "Rust Proj");
        let upd = client
            .projects()
            .update("p-1", Some("Renamed Proj"), None)
            .await
            .unwrap();
        assert_eq!(upd.name, "Renamed Proj");
        chat.move_to_project(Some("p-1")).await.unwrap();
        let att = client
            .projects()
            .upload_attachment("p-1", "spec.md", "text/markdown", b"# Spec".to_vec())
            .await
            .unwrap();
        assert_eq!(att.id, "att-9");
        let atts = client.projects().list_attachments("p-1").await.unwrap();
        assert_eq!(atts.len(), 1);
        client
            .projects()
            .delete_attachment("p-1", "att-9")
            .await
            .unwrap();
        client.projects().delete("p-1").await.unwrap();

        client.close().await.unwrap();
    });

    let _ = stop_tx.send(());
    let _ = std::net::TcpStream::connect(format!("127.0.0.1:{port}"));
    handle.join().unwrap();
}

#[test]
fn sentinel_runtime_audio_types_and_browser_login_validation() {
    use webaiprovider::{
        AttachmentInput, AudioConfig, AudioFormat, Client, ProjectOptions, ProviderType,
        ResearchSession, SentinelRuntime, TranscriptionEventKind, TranscriptionResult,
    };
    use webaiprovider_browser_auth::login_interactive;

    let srt = SentinelRuntime::new().unwrap();
    let req_tok = srt
        .build_requirement_token("free", "chatgpt-send", "Mozilla/5.0")
        .unwrap();
    assert!(req_tok.starts_with("gAAAAAC"));
    let bundle = srt
        .solve_challenge(
            r#"{"prepare_token":"prep-rs","proofofwork":{"required":false},"turnstile":{"required":false}}"#,
            "Mozilla/5.0",
            Some(&req_tok),
        )
        .unwrap();
    assert!(bundle.contains("prep-rs"));
    srt.clear().unwrap();

    let att = AttachmentInput::from_bytes("note.txt", b"hello".to_vec(), Some("text/plain"));
    assert_eq!(att.name.as_deref(), Some("note.txt"));
    let cfg = AudioConfig::default();
    assert_eq!(cfg.format, AudioFormat::Pcm16);
    assert_eq!(cfg.sample_rate_hz, 16000);
    assert_ne!(
        TranscriptionEventKind::SessionStarted,
        TranscriptionEventKind::Error
    );

    let opts = ProjectOptions::from_json(r#"{"fields":["name"],"remove_sources":true}"#.to_string());
    assert_eq!(opts.fields, vec!["name".to_string()]);
    assert!(opts.remove_sources);

    let res = TranscriptionResult::from_json(
        r#"{"text":"hello","provider":"chatgpt","language":"en"}"#.to_string(),
    );
    assert_eq!(res.text, "hello");
    assert_eq!(res.language.as_deref(), Some("en"));

    let rs = ResearchSession::from_json(
        r#"{"status":"waiting_for_approval","session_id":"rs-1","conversation_id":"c-1"}"#
            .to_string(),
    );
    assert_eq!(rs.status, "waiting_for_approval");
    assert_eq!(rs.session_id, "rs-1");

    // Verify AudioView / verify_account / prepare / projects list_chats+options require an open client cleanly.
    let client = Client::from_cookies(
        ProviderType::ChatGPT,
        [("__Secure-next-auth.session-token", "tok")],
    )
    .unwrap();
    assert!(client.verify_account().is_err());
    assert!(client.chats().prepare("c-1").is_err());
    assert!(client.projects().options().is_err());
    assert!(client.audio().transcribe(&[], &cfg, None).is_err());

    let rt = Runtime::shared().unwrap();
    assert!(login_interactive(
        &rt,
        ProviderType::ChatGPT,
        Some("nonexistent-browser-xyz"),
        None,
        500,
        true,
        None
    )
    .is_err());

    // Ergonomic `from_*` factories on Account / Client / AsyncClient & BrowserAuth extension traits.
    use std::collections::BTreeMap;
    use webaiprovider::{CredentialStore, MemoryCredentialStore, StoredAccount};
    use webaiprovider_browser_auth::prelude::*;

    let shared_acc = Account::from_shared_cookies(
        ProviderType::ChatGPT,
        [("__Secure-next-auth.session-token", "tok-shared")],
    )
    .unwrap();
    assert_eq!(shared_acc.provider(), Some(ProviderType::ChatGPT));

    let store = MemoryCredentialStore::new();
    let mut cookies_map = BTreeMap::new();
    cookies_map.insert("sessionKey".to_string(), "sk-ant-store".to_string());
    store
        .save(&StoredAccount {
            provider: ProviderType::Claude,
            id: "claude-work".to_string(),
            name: "Claude Work".to_string(),
            cookies: cookies_map,
        })
        .unwrap();
    let store_acc = Account::from_store(&store, ProviderType::Claude, "claude-work").unwrap();
    assert_eq!(store_acc.id(), "claude-work");
    let store_client = Client::from_store(&store, ProviderType::Claude, "claude-work").unwrap();
    assert_eq!(store_client.provider(), Some(ProviderType::Claude));
    let async_store_client =
        AsyncClient::from_store(&store, ProviderType::Claude, "claude-work").unwrap();
    assert_eq!(async_store_client.provider(), Some(ProviderType::Claude));
    assert!(Account::from_store(&store, ProviderType::Claude, "missing-id").is_err());

    assert!(Account::from_browser(
        ProviderType::ChatGPT,
        Some("__nonexistent_wp_browser__"),
        None
    )
    .is_err());
    assert!(Client::from_browser(
        ProviderType::ChatGPT,
        Some("__nonexistent_wp_browser__"),
        None
    )
    .is_err());
    assert!(test_block_on(AsyncClient::from_login_async(
        ProviderType::ChatGPT,
        Some("__nonexistent_wp_browser__"),
        None,
        500,
        true
    ))
    .is_err());
    assert!(Account::list_profiles(Some("__nonexistent_wp_browser__")).is_ok());
}
