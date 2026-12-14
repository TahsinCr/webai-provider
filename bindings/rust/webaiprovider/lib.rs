mod client;
pub mod error;
pub mod stream;

use std::ffi::{c_char, CStr};
use std::fmt;
use std::mem::MaybeUninit;
use std::ptr::null;
use std::slice;
use std::str::FromStr;

use webaiprovider_sys as sys;

pub use client::{
    Account, AccountOptions, AudioView, CancelToken, ChatSendOptions, ChatsView, Client,
    ClientOptions, ModelsView, ProjectsView, ResearchView, Runtime,
};
pub use error::{ErrorKind, Result, WebAIError};
pub use stream::{
    JspbDecoder, OperationState, ResearchStatus, SseDecoder, SseFrame, StreamEvent,
    StreamEventKind, TimingSnapshot, ToolKind,
};

#[derive(Debug, Copy, Clone, PartialEq, Eq, Hash)]
pub enum ProviderType {
    ChatGPT,
    Claude,
    Gemini,
    Grok,
}

impl ProviderType {
    pub fn to_raw(self) -> sys::wp_provider_type_t {
        match self {
            Self::ChatGPT => sys::WP_PROVIDER_CHATGPT,
            Self::Claude => sys::WP_PROVIDER_CLAUDE,
            Self::Gemini => sys::WP_PROVIDER_GEMINI,
            Self::Grok => sys::WP_PROVIDER_GROK,
        }
    }

    pub fn from_raw(raw: sys::wp_provider_type_t) -> Option<Self> {
        match raw {
            sys::WP_PROVIDER_CHATGPT => Some(Self::ChatGPT),
            sys::WP_PROVIDER_CLAUDE => Some(Self::Claude),
            sys::WP_PROVIDER_GEMINI => Some(Self::Gemini),
            sys::WP_PROVIDER_GROK => Some(Self::Grok),
            _ => None,
        }
    }

    pub fn as_str(self) -> &'static str {
        unsafe { CStr::from_ptr(sys::wp_provider_type_name(self.to_raw())) }
            .to_str()
            .unwrap_or("unknown")
    }
}

impl FromStr for ProviderType {
    type Err = WebAIError;

    fn from_str(s: &str) -> Result<Self> {
        let parsed = unsafe { sys::wp_provider_type_parse(error::str_view(s)) };
        Self::from_raw(parsed).ok_or_else(|| WebAIError {
            status: sys::WP_ERR_INVALID_ARG,
            kind: ErrorKind::InvalidArg,
            code: "invalid_arg".to_string(),
            provider: String::new(),
            http_status: 0,
            retry_after_ms: None,
            message_submitted: None,
            capability: 0,
            fatal: true,
            message: format!("Unknown provider type: {s}"),
        })
    }
}

impl fmt::Display for ProviderType {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.as_str())
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
#[repr(i32)]
pub enum Capability {
    Chat = sys::WP_CAP_CHAT,
    Temporary = sys::WP_CAP_TEMPORARY,
    History = sys::WP_CAP_HISTORY,
    Rename = sys::WP_CAP_RENAME,
    Delete = sys::WP_CAP_DELETE,
    Auth = sys::WP_CAP_AUTH,
    Attachments = sys::WP_CAP_ATTACHMENTS,
    Resources = sys::WP_CAP_RESOURCES,
    Projects = sys::WP_CAP_PROJECTS,
    ProjectCreate = sys::WP_CAP_PROJECT_CREATE,
    ProjectUpdate = sys::WP_CAP_PROJECT_UPDATE,
    ProjectDelete = sys::WP_CAP_PROJECT_DELETE,
    ProjectMembership = sys::WP_CAP_PROJECT_MEMBERSHIP,
    Models = sys::WP_CAP_MODELS,
    Effort = sys::WP_CAP_EFFORT,
    MessageEdit = sys::WP_CAP_MESSAGE_EDIT,
    MessageRetry = sys::WP_CAP_MESSAGE_RETRY,
    ChatBranch = sys::WP_CAP_CHAT_BRANCH,
    WebSearch = sys::WP_CAP_WEB_SEARCH,
    ImageGeneration = sys::WP_CAP_IMAGE_GENERATION,
    DeepResearch = sys::WP_CAP_DEEP_RESEARCH,
    Transcribe = sys::WP_CAP_TRANSCRIBE,
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum LifecycleState {
    Created,
    Opening,
    Open,
    OpenFailed,
    Closing,
    Closed,
    CloseFailed,
}

impl LifecycleState {
    pub(crate) fn from_raw(raw: sys::wp_lifecycle_state_t) -> Self {
        match raw {
            sys::WP_LIFECYCLE_CREATED => Self::Created,
            sys::WP_LIFECYCLE_OPENING => Self::Opening,
            sys::WP_LIFECYCLE_OPEN => Self::Open,
            sys::WP_LIFECYCLE_OPEN_FAILED => Self::OpenFailed,
            sys::WP_LIFECYCLE_CLOSING => Self::Closing,
            sys::WP_LIFECYCLE_CLOSED => Self::Closed,
            _ => Self::CloseFailed,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CookiePolicyInfo {
    pub provider: Option<ProviderType>,
    pub origin: String,
    pub host: String,
    pub browser_domain: String,
    pub required_cookie: String,
    pub allow_chunks: bool,
}

pub fn abi_version() -> u32 {
    unsafe { sys::wp_abi_version() }
}

pub fn version_string() -> &'static str {
    unsafe { CStr::from_ptr(sys::wp_version_string()) }
        .to_str()
        .unwrap_or("")
}

pub fn cookie_policy_info(provider: ProviderType) -> Result<CookiePolicyInfo> {
    let info = MaybeUninit::<sys::wp_cookie_policy_info_t>::zeroed();
    let mut i = unsafe { info.assume_init() };
    i.struct_size = std::mem::size_of::<sys::wp_cookie_policy_info_t>() as u32;
    let mut err = error::ErrorGuard::new();
    let rc = unsafe { sys::wp_cookie_policy_get(provider.to_raw(), &mut i, err.as_mut_ptr()) };
    if rc != sys::WP_OK {
        return Err(err.into_error(rc));
    }
    Ok(CookiePolicyInfo {
        provider: ProviderType::from_raw(i.provider),
        origin: error::view_to_string(i.origin),
        host: error::view_to_string(i.host),
        browser_domain: error::view_to_string(i.browser_domain),
        required_cookie: error::view_to_string(i.required_cookie),
        allow_chunks: i.allow_chunks != 0,
    })
}

pub fn cookie_policy_validate(provider: ProviderType, cookies: &[(&str, &str)]) -> Result<()> {
    let kvs: Vec<sys::wp_kv_t> = cookies
        .iter()
        .map(|(k, v)| sys::wp_kv_t {
            key: error::str_view(k),
            value: error::str_view(v),
        })
        .collect();
    let list = sys::wp_kv_list_t {
        items: if kvs.is_empty() { null() } else { kvs.as_ptr() },
        count: kvs.len(),
    };
    let mut err = error::ErrorGuard::new();
    let rc = unsafe { sys::wp_cookie_policy_validate(provider.to_raw(), list, err.as_mut_ptr()) };
    if rc != sys::WP_OK {
        return Err(err.into_error(rc));
    }
    Ok(())
}

pub fn sentinel_fnv1a_utf8(input: &str) -> Result<String> {
    let mut hex = [0 as c_char; 9];
    let mut err = error::ErrorGuard::new();
    let rc = unsafe {
        sys::wp_sentinel_fnv1a_utf8(error::str_view(input), hex.as_mut_ptr(), err.as_mut_ptr())
    };
    if rc != sys::WP_OK {
        return Err(err.into_error(rc));
    }
    Ok(unsafe { CStr::from_ptr(hex.as_ptr()) }
        .to_string_lossy()
        .into_owned())
}

pub fn parse_retry_after_ms(value: &str, now_unix_sec: Option<i64>) -> Option<i64> {
    let mut delay_ms: i64 = -1;
    let rc = unsafe {
        sys::wp_retry_after_parse(
            error::str_view(value),
            now_unix_sec.unwrap_or(-1),
            &mut delay_ms,
        )
    };
    (rc == sys::WP_OK && delay_ms >= 0).then_some(delay_ms)
}

pub fn lz4_compress(src: &[u8]) -> Result<Vec<u8>> {
    let mut owned = MaybeUninit::<sys::wp_owned_bytes_t>::zeroed();
    let mut err = error::ErrorGuard::new();
    let rc = unsafe {
        sys::wp_lz4_compress(
            error::bytes_view(src),
            null(),
            owned.as_mut_ptr(),
            err.as_mut_ptr(),
        )
    };
    let mut owned = unsafe { owned.assume_init() };
    if rc != sys::WP_OK {
        unsafe { sys::wp_owned_bytes_free(&mut owned) };
        return Err(err.into_error(rc));
    }
    let out = if owned.data.is_null() || owned.len == 0 {
        Vec::new()
    } else {
        unsafe { slice::from_raw_parts(owned.data, owned.len) }.to_vec()
    };
    unsafe { sys::wp_owned_bytes_free(&mut owned) };
    Ok(out)
}

pub fn lz4_decompress(src: &[u8], max_output_bytes: usize) -> Result<Vec<u8>> {
    let mut owned = MaybeUninit::<sys::wp_owned_bytes_t>::zeroed();
    let mut err = error::ErrorGuard::new();
    let rc = unsafe {
        sys::wp_lz4_decompress(
            error::bytes_view(src),
            max_output_bytes,
            null(),
            owned.as_mut_ptr(),
            err.as_mut_ptr(),
        )
    };
    let mut owned = unsafe { owned.assume_init() };
    if rc != sys::WP_OK {
        unsafe { sys::wp_owned_bytes_free(&mut owned) };
        return Err(err.into_error(rc));
    }
    let out = if owned.data.is_null() || owned.len == 0 {
        Vec::new()
    } else {
        unsafe { slice::from_raw_parts(owned.data, owned.len) }.to_vec()
    };
    unsafe { sys::wp_owned_bytes_free(&mut owned) };
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn abi_primitives_decoders_and_policies() {
        assert_eq!(abi_version(), 1 << 16);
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
            client.open().unwrap();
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
        }

        let _ = stop_tx.send(());
        let _ = std::net::TcpStream::connect(format!("127.0.0.1:{port}"));
        handle.join().unwrap();
    }
}
