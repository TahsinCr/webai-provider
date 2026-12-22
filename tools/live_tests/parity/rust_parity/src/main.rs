//! Stage 2 Rust full-path parity runner against wp_replay_server (0 remote requests).

use std::time::Instant;

use webaiprovider::{Account, AccountOptions, AudioFormat, ErrorKind, ProviderOptions, ProviderType, Runtime, SendOptions, StreamEventKind, WebAIProvider};

fn parse_provider(s: &str) -> ProviderType {
    match s {
        "claude" => ProviderType::Claude,
        "gemini" => ProviderType::Gemini,
        "grok" => ProviderType::Grok,
        _ => ProviderType::ChatGPT,
    }
}

fn dummy_cookie(p: ProviderType) -> (&'static str, &'static str) {
    match p {
        ProviderType::Claude => ("sessionKey", "sk-ant-parity-dummy"),
        ProviderType::Gemini => ("__Secure-1PSID", "parity_dummy_psid"),
        ProviderType::Grok => ("sso", "parity_dummy_sso"),
        _ => ("__Secure-next-auth.session-token", "parity_dummy_cookie"),
    }
}

fn json_esc(s: &str) -> String {
    s.replace('\\', "\\\\").replace('"', "\\\"").replace('\n', " ")
}

fn main() {
    let mut origin = String::new();
    let mut prov_name = "chatgpt".to_owned();
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--origin" => origin = args.next().unwrap_or_default(),
            "--provider" => prov_name = args.next().unwrap_or_else(|| "chatgpt".into()),
            _ => {}
        }
    }
    if origin.is_empty() {
        eprintln!("Usage: webai-parity-rust --origin http://127.0.0.1:<port> [--provider chatgpt]");
        std::process::exit(2);
    }

    let ptype = parse_provider(&prov_name);
    let (ck, cv) = dummy_cookie(ptype);
    let mut passed = 0usize;
    let mut failed = 0usize;
    let mut checks_json = Vec::new();
    let mut rec = |name: &str, ok: bool, ms: u128, note: &str| {
        if ok {
            passed += 1;
        } else {
            failed += 1;
        }
        if note.is_empty() {
            checks_json.push(format!(r#"{{"name":"{name}","ok":{ok},"ms":{ms}}}"#));
        } else {
            checks_json.push(format!(
                r#"{{"name":"{name}","ok":{ok},"ms":{ms},"note":"{}"}}"#,
                json_esc(note)
            ));
        }
    };

    let rt = Runtime::new().expect("runtime");
    let aopts = AccountOptions {
        id: "parity".into(),
        name: "parity".into(),
        ..AccountOptions::default()
    };
    let acc = Account::from_cookies(&rt, ptype, &[(ck, cv)], &aopts).expect("account");
    let copts = ProviderOptions {
        origin_override: origin,
        allow_private_ips: true,
        verify_tls: false,
        ..ProviderOptions::default()
    };
    let cli: WebAIProvider =
        WebAIProvider::create_with_options(&rt, &acc, &copts).expect("client");

    let t0 = Instant::now();
    match cli.open() {
        Ok(()) => rec("client.open", cli.capabilities() != 0, t0.elapsed().as_millis(), ""),
        Err(e) => {
            rec("client.open", false, t0.elapsed().as_millis(), &e.message);
            println!(
                r#"{{"binding":"rust","provider":"{prov_name}","passed":{passed},"failed":{failed},"checks":[{}]}}"#,
                checks_json.join(",")
            );
            std::process::exit(1);
        }
    }

    let t1 = Instant::now();
    match cli.models().list(false) {
        Ok(cat) => rec("models.list", !cat.models.is_empty(), t1.elapsed().as_millis(), ""),
        Err(e) => rec("models.list", false, t1.elapsed().as_millis(), &e.message),
    }

    let t2 = Instant::now();
    match cli.chats().list_page("", 10) {
        Ok(_) => rec("chats.list", true, t2.elapsed().as_millis(), ""),
        Err(e) => rec("chats.list", false, t2.elapsed().as_millis(), &e.message),
    }

    let t2p = Instant::now();
    match cli.projects().list_page("", 10) {
        Ok(_) => rec("projects.list", true, t2p.elapsed().as_millis(), ""),
        Err(e) => rec("projects.list", false, t2p.elapsed().as_millis(), &e.message),
    }

    let t2a = Instant::now();
    match cli.audio().limits() {
        Ok(_) => rec("audio.limits", true, t2a.elapsed().as_millis(), ""),
        Err(e) => rec("audio.limits", false, t2a.elapsed().as_millis(), &e.message),
    }

    let t2ai = Instant::now();
    let wav_path = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../../../fixtures/audio/sample_en.wav");
    match std::fs::read(&wav_path) {
        Ok(wav) => match cli.audio().inspect(&wav, "sample_en.wav", Some(AudioFormat::Wav), 16000, 1) {
            Ok(info) => {
                let ok = format!("{info:?}").to_lowercase().contains("wav");
                rec("audio.inspect", ok, t2ai.elapsed().as_millis(), if ok { "" } else { "not wav" });
            }
            Err(e) => rec("audio.inspect", false, t2ai.elapsed().as_millis(), &e.message),
        },
        Err(e) => rec("audio.inspect", false, t2ai.elapsed().as_millis(), &e.to_string()),
    }

    let t2av = Instant::now();
    match std::fs::read(&wav_path) {
        Ok(wav) => match cli.audio().validate(&wav, "sample_en.wav", Some(AudioFormat::Wav), 16000, 1) {
            Ok(info) => {
                let ok = format!("{info:?}").to_lowercase().contains("wav");
                rec("audio.validate", ok, t2av.elapsed().as_millis(), if ok { "" } else { "not wav" });
            }
            Err(e) => rec("audio.validate", false, t2av.elapsed().as_millis(), &e.message),
        },
        Err(e) => rec("audio.validate", false, t2av.elapsed().as_millis(), &e.to_string()),
    }

    let t2s = Instant::now();
    let sopts = SendOptions {
        temporary: true,
        ..SendOptions::default()
    };
    match cli.chats().create_operation("parity stream", &sopts) {
        Ok(op) => {
            let obs = op.register_observer().ok();
            let res = op.start();
            let polled = op.poll_events(0, 512).map(|(evs, _, _)| evs).unwrap_or_default();
            if let Some(id) = obs {
                op.unregister_observer(id);
            }
            match res {
                Ok(resp) => {
                    let done = polled.iter().any(|ev| {
                        matches!(ev.kind, StreamEventKind::GenerationEnd | StreamEventKind::StatusTerminal)
                    });
                    let ok = done && !resp.text.is_empty();
                    rec(
                        "messages.send_stream",
                        ok,
                        t2s.elapsed().as_millis(),
                        if ok { "" } else { "empty/incomplete stream" },
                    );
                }
                Err(e) => rec("messages.send_stream", false, t2s.elapsed().as_millis(), &e.message),
            }
        }
        Err(e) => rec("messages.send_stream", false, t2s.elapsed().as_millis(), &e.message),
    }

    if ptype == ProviderType::ChatGPT {
        let t3 = Instant::now();
        match cli.projects().project("proj_fb").list_attachments() {
            Ok(atts) => {
                let ok = atts.iter().any(|a| a.id == "file_fb_1");
                rec(
                    "projects.att_404_fallback",
                    ok,
                    t3.elapsed().as_millis(),
                    if ok { "" } else { "missing file_fb_1" },
                );
            }
            Err(e) => rec(
                "projects.att_404_fallback",
                false,
                t3.elapsed().as_millis(),
                &e.message,
            ),
        }
    }

    let t4 = Instant::now();
    match cli.projects().get("fault_404") {
        Ok(_) => rec("errors.not_found", false, t4.elapsed().as_millis(), "expected RemoteNotFound"),
        Err(e) => rec(
            "errors.not_found",
            e.kind == ErrorKind::RemoteNotFound,
            t4.elapsed().as_millis(),
            if e.kind == ErrorKind::RemoteNotFound { "" } else { &e.message },
        ),
    }

    let t5 = Instant::now();
    match cli.projects().get("fault_501") {
        Ok(_) => rec("errors.unsupported_501", false, t5.elapsed().as_millis(), "expected UnsupportedOperation"),
        Err(e) => rec(
            "errors.unsupported_501",
            e.kind == ErrorKind::UnsupportedOperation,
            t5.elapsed().as_millis(),
            if e.kind == ErrorKind::UnsupportedOperation { "" } else { &e.message },
        ),
    }

    let _ = cli.close();
    rec("client.close", true, 0, "");
    println!(
        r#"{{"binding":"rust","provider":"{prov_name}","passed":{passed},"failed":{failed},"checks":[{}]}}"#,
        checks_json.join(",")
    );
    if failed > 0 {
        std::process::exit(1);
    }
}
