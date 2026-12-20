use std::future::Future;
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::pin::Pin;
use std::sync::{Arc, Condvar, Mutex};
use std::task::{Context, Poll, Wake, Waker};
use std::thread;
use std::time::{SystemTime, UNIX_EPOCH};

use webaiprovider::{
    Account, AccountOptions, AsyncGrokWebAIProvider, ChatGPTModels, ChatGPTWebAIProvider,
    ClaudeWebAIProvider, GeminiWebAIProvider, GrokWebAIProvider, ProviderOptions, ProviderType,
    Runtime, SendOptions,
};
use webaiprovider_browser_auth::prelude::*;
use webaiprovider_browser_auth::{
    cdp_extract_cookies, extract_cookies_from_profile, login_interactive,
};

struct Signal(Mutex<bool>, Condvar);

impl Wake for Signal {
    fn wake(self: Arc<Self>) {
        *self.0.lock().unwrap() = true;
        self.1.notify_all();
    }
}

/// Minimal zero-dependency single-threaded executor polling multiple futures concurrently.
fn run_all<F: Future>(futures: Vec<F>) -> Vec<F::Output> {
    let signal = Arc::new(Signal(Mutex::new(false), Condvar::new()));
    let waker = Waker::from(Arc::clone(&signal));
    let mut cx = Context::from_waker(&waker);

    let mut pinned: Vec<Pin<Box<F>>> = futures.into_iter().map(Box::pin).collect();
    let mut slots: Vec<Option<F::Output>> = (0..pinned.len()).map(|_| None).collect();
    let mut remaining = pinned.len();

    while remaining > 0 {
        let mut progressed = false;
        for (i, fut) in pinned.iter_mut().enumerate() {
            if slots[i].is_some() {
                continue;
            }
            if let Poll::Ready(val) = fut.as_mut().poll(&mut cx) {
                slots[i] = Some(val);
                remaining -= 1;
                progressed = true;
            }
        }
        if remaining > 0 && !progressed {
            let mut guard = signal.0.lock().unwrap();
            while !*guard {
                guard = signal.1.wait(guard).unwrap();
            }
            *guard = false;
        }
    }

    slots.into_iter().map(Option::unwrap).collect()
}

fn block_on<F: Future>(fut: F) -> F::Output {
    run_all(vec![fut]).into_iter().next().unwrap()
}

fn read_http_request(stream: &mut TcpStream) -> Option<(String, String)> {
    let mut buf = Vec::new();
    let mut tmp = [0u8; 4096];
    let header_end;
    loop {
        let n = stream.read(&mut tmp).ok()?;
        if n == 0 {
            return None;
        }
        buf.extend_from_slice(&tmp[..n]);
        if let Some(pos) = buf.windows(4).position(|w| w == b"\r\n\r\n") {
            header_end = pos + 4;
            break;
        }
    }
    let header_str = String::from_utf8_lossy(&buf[..header_end]).into_owned();
    let first_line = header_str.lines().next()?.to_owned();
    let content_len: usize = header_str
        .lines()
        .find_map(|line| {
            let lower = line.to_ascii_lowercase();
            lower
                .strip_prefix("content-length:")
                .and_then(|v| v.trim().parse().ok())
        })
        .unwrap_or(0);
    while buf.len() < header_end + content_len {
        let n = stream.read(&mut tmp).ok()?;
        if n == 0 {
            break;
        }
        buf.extend_from_slice(&tmp[..n]);
    }
    let body = String::from_utf8_lossy(
        &buf[header_end..header_end + content_len.min(buf.len() - header_end)],
    )
    .into_owned();
    Some((first_line, body))
}

fn send_resp(stream: &mut TcpStream, status: &str, content_type: &str, body: &[u8]) {
    let hdr = format!(
        "HTTP/1.1 {status}\r\nContent-Type: {content_type}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
        body.len()
    );
    let _ = stream.write_all(hdr.as_bytes());
    let _ = stream.write_all(body);
    let _ = stream.flush();
}

fn start_mock_server<F>(handler: F) -> (String, std::net::SocketAddr, thread::JoinHandle<()>)
where
    F: Fn(&str, &str, &mut TcpStream) + Send + Sync + 'static,
{
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let origin = format!("http://127.0.0.1:{}", addr.port());
    let handler = Arc::new(handler);
    let handle = thread::spawn(move || {
        for stream in listener.incoming().flatten() {
            let h = Arc::clone(&handler);
            thread::spawn(move || {
                let mut sock = stream;
                if let Some((first, body)) = read_http_request(&mut sock) {
                    h(&first, &body, &mut sock);
                }
            });
        }
    });
    (origin, addr, handle)
}

#[test]
fn concrete_providers_compile_time_narrowing_and_memory_share() {
    let project_bodies = Arc::new(Mutex::new(Vec::<String>::new()));
    let moved_chat = Arc::new(Mutex::new(false));
    let branched_chat = Arc::new(Mutex::new(false));

    let pb = Arc::clone(&project_bodies);
    let mc = Arc::clone(&moved_chat);
    let bc = Arc::clone(&branched_chat);

    let (origin, _addr, _srv) = start_mock_server(move |first, body, sock| {
        if first.starts_with("GET /api/auth/session") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"accessToken":"tok-gpt","user":{"id":"u1"}}"#,
            );
        } else if first.starts_with("GET /backend-api/models") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"models":[{"slug":"gpt-5-6-instant","title":"GPT-5.6 Instant"}]}"#,
            );
        } else if first.starts_with("POST /backend-api/projects ") {
            pb.lock().unwrap().push(body.to_owned());
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"resource":{"id":"proj-priv","name":"Private"}}"#,
            );
        } else if first.starts_with("PATCH /backend-api/conversation/c-1") {
            *mc.lock().unwrap() = true;
            send_resp(sock, "200 OK", "application/json", br#"{"success":true}"#);
        } else if first.starts_with("GET /api/bootstrap") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"account":{"memberships":[{"organization":{"uuid":"org-1","capabilities":["chat"]}}]}}"#,
            );
        } else if first.starts_with("GET /api/organizations/org-1/model_selector/chat") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"models":[{"id":"claude-sonnet-4-6"}]}"#,
            );
        } else if first.starts_with("GET /api/organizations") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"[{"uuid":"org-1","name":"Org"}]"#,
            );
        } else if first.starts_with("GET /app") {
            send_resp(
                sock,
                "200 OK",
                "text/html",
                br#"<html>"SNlM0e":"sn-tok:1","cfb2h":"bl-1"</html>"#,
            );
        } else if first.contains("batchexecute") {
            *bc.lock().unwrap() = true;
            send_resp(sock, "200 OK", "text/plain", b")]}'\n12\n[[\"c-new\"]]\n");
        } else if first.starts_with("POST /rest/modes") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"defaultModeId":"auto","modes":[{"id":"auto","title":"Auto","availability":{"available":{}}},{"id":"fast","title":"Fast","modelMode":"MODEL_MODE_FAST","availability":{"available":{}}}]}"#,
            );
        } else if first.starts_with("POST /rest/models") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"models":[{"modelId":"grok-3","modelMode":"MODEL_MODE_FAST","name":"Grok 3"}]}"#,
            );
        } else {
            send_resp(sock, "200 OK", "application/json", br#"{"userId":"u1"}"#);
        }
    });

    let rt = Runtime::shared().unwrap();
    let opts = ProviderOptions {
        origin_override: origin,
        allow_private_ips: true,
        ..Default::default()
    };

    // ChatGPT: concrete narrowing for move_to and create_with_memory_share
    let gpt_acc = Account::from_cookies(
        &rt,
        ProviderType::ChatGPT,
        &[("__Secure-next-auth.session-token", "s"), ("oai-did", "d")],
        &AccountOptions::default(),
    )
    .unwrap();
    let gpt = ChatGPTWebAIProvider::create_with_options(&rt, &gpt_acc, &opts).unwrap();
    gpt.open().unwrap();
    let _proj = gpt
        .projects()
        .create_with_memory_share("Private", "Local only", false)
        .unwrap();
    gpt.chats().chat("c-1").move_to(Some("proj-priv")).unwrap();
    assert!(*moved_chat.lock().unwrap());
    assert!(project_bodies
        .lock()
        .unwrap()
        .iter()
        .any(|b| b.contains(r#""memory_scope":"project_only""#)));
    let _ = ChatGPTModels::GPT_5_6_INSTANT;
    gpt.close().unwrap();

    // Claude mismatch guard
    assert!(ClaudeWebAIProvider::create_with_options(&rt, &gpt_acc, &opts).is_err());

    // Claude concrete provider
    let cl_acc = Account::from_cookies(
        &rt,
        ProviderType::Claude,
        &[("sessionKey", "sk-ant")],
        &AccountOptions::default(),
    )
    .unwrap();
    let cl = ClaudeWebAIProvider::create_with_options(&rt, &cl_acc, &opts).unwrap();
    cl.open().unwrap();
    cl.close().unwrap();

    // Gemini concrete provider (branch compiles only for SupportsBranch)
    let gm_acc = Account::from_cookies(
        &rt,
        ProviderType::Gemini,
        &[("__Secure-1PSID", "p"), ("SID", "s")],
        &AccountOptions::default(),
    )
    .unwrap();
    let gm = GeminiWebAIProvider::create_with_options(&rt, &gm_acc, &opts).unwrap();
    gm.open().unwrap();
    gm.close().unwrap();

    // Grok concrete provider
    let gk_acc = Account::from_cookies(
        &rt,
        ProviderType::Grok,
        &[("sso", "g")],
        &AccountOptions::default(),
    )
    .unwrap();
    let gk = GrokWebAIProvider::create_with_options(&rt, &gk_acc, &opts).unwrap();
    gk.open().unwrap();
    gk.close().unwrap();
}

#[test]
fn a2_shared_reactor_48_concurrent_requests_and_streams() {
    let grok_ndjson = std::fs::read_to_string(
        std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("..")
            .join("..")
            .join("fixtures")
            .join("providers")
            .join("grok_stream.ndjson"),
    )
    .unwrap();

    let (origin, _addr, _srv) = start_mock_server(move |first, _body, sock| {
        if first.starts_with("GET /rest/app-chat/conversations") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"conversations":[{"conversationId":"grk-1","title":"Grok Chat"}]}"#,
            );
        } else if first.starts_with("POST /rest/modes") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"defaultModeId":"auto","modes":[{"id":"auto","title":"Auto","availability":{"available":{}}},{"id":"fast","title":"Fast","modelMode":"MODEL_MODE_FAST","availability":{"available":{}}}]}"#,
            );
        } else if first.starts_with("POST /rest/models") {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"models":[{"modelId":"grok-3","modelMode":"MODEL_MODE_FAST","name":"Grok 3"}]}"#,
            );
        } else if first.starts_with("POST /rest/app-chat/conversations/new") {
            send_resp(
                sock,
                "200 OK",
                "application/x-ndjson",
                grok_ndjson.as_bytes(),
            );
        } else {
            send_resp(
                sock,
                "200 OK",
                "application/json",
                br#"{"userId":"grok-u1"}"#,
            );
        }
    });

    let rt = Runtime::shared().unwrap();
    let acc = Account::from_cookies(
        &rt,
        ProviderType::Grok,
        &[("sso", "tok-grok")],
        &AccountOptions::default(),
    )
    .unwrap();
    let opts = ProviderOptions {
        origin_override: origin,
        allow_private_ips: true,
        ..Default::default()
    };
    let provider = AsyncGrokWebAIProvider::create_with_options(&rt, &acc, &opts).unwrap();
    block_on(provider.open()).unwrap();

    // 32 concurrent list_page futures on 1 shared C reactor thread
    let list_futs: Vec<_> = (0..32)
        .map(|_| {
            let p = provider.clone();
            async move { p.chats().list_page("", 10).await }
        })
        .collect();
    let list_res = run_all(list_futs);
    assert_eq!(list_res.len(), 32);
    for r in list_res {
        let page = r.unwrap();
        assert_eq!(page.items.len(), 1);
        assert_eq!(page.items[0].id, "grk-1");
    }

    // 16 concurrent AsyncMessageOperation streams on the same shared C reactor thread
    let stream_futs: Vec<_> = (0..16)
        .map(|_| {
            let p = provider.clone();
            async move {
                let op = p
                    .chats()
                    .operation("hi from rust a2", &SendOptions::new())?;
                op.collect().await
            }
        })
        .collect();
    let stream_res = run_all(stream_futs);
    assert_eq!(stream_res.len(), 16);
    for r in stream_res {
        let resp = r.unwrap();
        assert_eq!(resp.text, "Answer!");
    }

    block_on(provider.close()).unwrap();
}

#[test]
fn browser_auth_sqlite_and_login_validation() {
    let stamp = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    let dir = std::env::temp_dir().join(format!("wp_rust_bauth_{stamp}"));
    std::fs::create_dir_all(&dir).unwrap();
    let missing_db = dir.join("missing.sqlite");
    assert!(extract_cookies_from_profile(
        ProviderType::ChatGPT,
        "firefox",
        missing_db.to_str().unwrap(),
        None,
    )
    .is_err());

    let rt = Runtime::shared().unwrap();
    assert!(
        cdp_extract_cookies(&rt, ProviderType::ChatGPT, "http://127.0.0.1:1", 200, None).is_err()
    );
    assert!(login_interactive(
        &rt,
        ProviderType::ChatGPT,
        Some("definitely-missing-browser"),
        None,
        200,
        true,
        None,
    )
    .is_err());

    // Ensure BrowserProviderExt / BrowserAsyncProviderExt compile on concrete WebAIProvider types.
    let _ = ChatGPTWebAIProvider::from_browser as fn(ProviderType, Option<&str>, Option<&str>) -> _;
    let _ = std::fs::remove_dir_all(&dir);
}
