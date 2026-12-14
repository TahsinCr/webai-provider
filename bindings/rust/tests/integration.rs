use std::ffi::{c_char, c_int, c_void, CString};
use std::ptr::null_mut;

use webaiprovider::{
    abi_version, cookie_policy_info, cookie_policy_validate, lz4_compress, lz4_decompress,
    parse_retry_after_ms, sentinel_fnv1a_utf8, version_string, Account, CancelToken,
    ChatSendOptions, Client, ClientOptions, JspbDecoder, LifecycleState, OperationState,
    ProviderType, Runtime, SseDecoder, StreamEventKind,
};
use webaiprovider_browser_auth::{
    abi_version as browser_auth_abi_version, extract_cookies_from_profile,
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
    assert_eq!(abi_version(), 1 << 16);
    assert_eq!(unsafe { webaiprovider::sys::wp_abi_version() }, abi_version());
    assert_eq!(version_string(), "2.3.1");
    assert_eq!("gemini".parse::<ProviderType>().unwrap(), ProviderType::Gemini);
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
    assert!(sse.feed(b"\xEF\xBB\xBFevent: delta\r", false).unwrap().is_empty());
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

            let (status, ctype, body): (&str, &str, Vec<u8>) =
                if method == "GET" && path == "/api/auth/session" {
                    ("200 OK", "application/json", br#"{"accessToken":"tok-rs"}"#.to_vec())
                } else if method == "GET" && path == "/backend-api/models" {
                    ("200 OK", "application/json", br#"{"models":[{"slug":"gpt-5"}]}"#.to_vec())
                } else if method == "POST" && path == "/backend-api/f/conversation" {
                    ("200 OK", "text/event-stream", gpt_sse.clone())
                } else if method == "GET" && path == "/api/bootstrap" {
                    let s = format!(
                        r#"{{"account":{{"memberships":[{{"organization":{{"uuid":"{org}","capabilities":["chat"]}}}}]}}}}"#
                    );
                    ("200 OK", "application/json", s.into_bytes())
                } else if method == "GET" && path == format!("/api/organizations/{org}/model_selector/chat") {
                    ("200 OK", "application/json", br#"{"models":[{"id":"claude-sonnet-4-6"}]}"#.to_vec())
                } else if method == "POST" && path == format!("/api/organizations/{org}/chat_conversations") {
                    ("200 OK", "application/json", br#"{"uuid":"cl-rs-1"}"#.to_vec())
                } else if method == "POST" && path.ends_with("/completion") {
                    ("200 OK", "text/event-stream", claude_sse.clone())
                } else if method == "GET" && path == "/app" {
                    ("200 OK", "text/html", br#""SNlM0e":"tok-rs","cfb2h":"bl-rs","FdrFJe":"0""#.to_vec())
                } else if method == "POST" && path.contains("/StreamGenerate") {
                    ("200 OK", "text/plain", gem_jspb.clone())
                } else if method == "GET" && path == "/rest/user-settings" {
                    ("200 OK", "application/json", b"{}".to_vec())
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
    let cases: Vec<(ProviderType, Vec<(&str, &str)>, &str, &str)> = vec![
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
        assert!(client.models().list(false).unwrap().contains(expected_model));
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
        assert_eq!(sqlite3_exec(db, sql.as_ptr(), null_mut(), null_mut(), null_mut()), 0);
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
