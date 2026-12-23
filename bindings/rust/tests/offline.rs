use std::collections::BTreeMap;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::{SystemTime, UNIX_EPOCH};

use webaiprovider::{
    abi_version, cookie_policy_info, cookie_policy_validate, extract_artifacts,
    extract_file_references, extract_sources, inspect_audio, lz4_compress, lz4_decompress,
    parse_retry_after_ms, query_items_json, resolve_model_selection_json, scan_markdown_links,
    search_models_json, sentinel_fnv1a_utf8, version_string, AsyncChatGPTWebAIProvider,
    AsyncWebAIProvider, AudioFormat, CancelToken, ChatGPTModels, ChatGPTWebAIProvider,
    ClaudeModels, CredentialStore, ErrorKind, ErrorPolicy, EventBus, FileCredentialStore,
    GeminiModels, GrokModels, JspbDecoder, MatchMode, MemoryCredentialStore, ModelSelection,
    Models, ProviderType, Reactor, Runtime, SentinelRuntime, SseDecoder, StoredAccount,
    WebAIProvider,
};

fn assert_send_sync<T: Send + Sync>() {}

#[test]
fn abi_version_decoders_lz4_and_static_send_sync() {
    assert_eq!(abi_version(), 0x30000);
    assert_eq!(version_string(), "3.3.0");
    let lim = webaiprovider::audio_limits_for_provider(ProviderType::ChatGPT).unwrap();
    assert_eq!(lim.max_bytes, Some(4 * 1024 * 1024));
    assert_eq!(lim.max_buffer_bytes, Some(4 * 1024 * 1024));
    assert_eq!(lim.max_duration_seconds, Some(300.0));
    assert_eq!(lim.max_utterance_seconds, Some(30.0));
    assert_eq!(lim.session_ttl_ms, Some(300_000));
    assert_eq!(lim.supports_language_hint, true);
    assert_eq!(lim.supports_auto_language, true);
    assert_eq!(lim.supports_conversation_context, true);
    assert_eq!(lim.requires_resampling, false);
    assert_eq!(lim.supported_languages, None);
    assert_eq!(
        lim.limit_kind("max_buffer_bytes"),
        webaiprovider::LimitKind::Known
    );
    assert_eq!(
        lim.limit_kind("max_concurrent_sessions"),
        webaiprovider::LimitKind::Unknown
    );
    assert!(webaiprovider::validate_audio_for_provider(
        ProviderType::ChatGPT,
        &[0u8; 64],
        "a.pcm",
        Some(AudioFormat::Pcm16),
        16000,
        1
    )
    .is_ok());
    assert!(webaiprovider::validate_audio_for_provider(
        ProviderType::ChatGPT,
        &[0u8; 64],
        "a.opus",
        Some(AudioFormat::Opus),
        16000,
        1
    )
    .is_err());
    let _cap = webaiprovider::Capability::TemporaryMultiTurn;
    assert_eq!(sentinel_fnv1a_utf8("seed-🚀").unwrap(), "91c6ee9b");
    assert_eq!(parse_retry_after_ms("4.25", None), Some(4250));
    assert_eq!(parse_retry_after_ms("bad", None), None);

    let data = b"webaiprovider-rust-lz4-".repeat(16);
    let comp = lz4_compress(&data).unwrap();
    assert_eq!(lz4_decompress(&comp, data.len() + 128).unwrap(), data);
    assert!(lz4_decompress(&comp, 8).is_err());

    let parent = CancelToken::new().unwrap();
    let child = parent.child().unwrap();
    assert!(!child.is_cancelled());
    parent.cancel();
    assert!(child.is_cancelled());

    let mut sse = SseDecoder::new().unwrap();
    let frames = sse.feed(b"event: msg\ndata: hi\n\n", true).unwrap();
    assert_eq!(frames.len(), 1);
    assert_eq!(frames[0].event, "msg");
    assert_eq!(frames[0].data, "hi");

    let mut jspb = JspbDecoder::new(")]}'\n", 1024 * 1024, false).unwrap();
    assert_eq!(jspb.feed(b")]}'\n3\n[1]\n", true).unwrap(), vec!["[1]"]);

    let rt = SentinelRuntime::new().unwrap();
    let req_tok = rt.build_requirement_token("", "", "").unwrap();
    assert!(req_tok.starts_with("gAAAAAC"));
    rt.clear();

    let policy = cookie_policy_info(ProviderType::Gemini).unwrap();
    assert_eq!(policy.origin, "https://gemini.google.com");
    assert!(cookie_policy_validate(
        ProviderType::Gemini,
        &[("__Secure-1PSID", "p"), ("SID", "s")]
    )
    .is_ok());
    assert_eq!(
        cookie_policy_validate(ProviderType::Gemini, &[("SID", "s")])
            .unwrap_err()
            .kind,
        ErrorKind::AccountPaused
    );

    assert_send_sync::<Runtime>();
    assert_send_sync::<Reactor>();
    assert_send_sync::<EventBus>();
    assert_send_sync::<WebAIProvider>();
    assert_send_sync::<ChatGPTWebAIProvider>();
    assert_send_sync::<AsyncWebAIProvider>();
    assert_send_sync::<AsyncChatGPTWebAIProvider>();
}

#[test]
fn event_bus_and_static_provider_models() {
    let bus = EventBus::with_policy(ErrorPolicy::Isolate);
    let count = Arc::new(AtomicUsize::new(0));
    let c1 = Arc::clone(&count);
    let _sub = bus.subscribe("chat.*", move |ev| {
        assert!(ev.name.starts_with("chat."));
        c1.fetch_add(1, Ordering::SeqCst);
    });
    let _panic_sub = bus.subscribe("chat.created", |_| {
        panic!("isolated failure");
    });
    let once_hit = Arc::new(AtomicUsize::new(0));
    let oh = Arc::clone(&once_hit);
    let _once = bus.once("chat.created", move |_| {
        oh.fetch_add(1, Ordering::SeqCst);
    });

    bus.emit("chat.created", Some("op-1"), Some("c-1"), "{}");
    bus.emit("chat.updated", None, Some("c-1"), "{}");
    bus.emit("project.created", None, Some("p-1"), "{}");
    assert_eq!(count.load(Ordering::SeqCst), 2);
    assert_eq!(once_hit.load(Ordering::SeqCst), 1);

    bus.close();
    assert!(bus.is_closed());
    assert_eq!(bus.subscriber_count(), 0);

    // Static typed models match C++20 catalogs
    assert_eq!(ChatGPTModels::all().len(), 21);
    assert_eq!(ClaudeModels::all().len(), 16);
    assert_eq!(GeminiModels::all().len(), 3);
    assert_eq!(GrokModels::all().len(), 4);

    let sel: ModelSelection =
        ChatGPTModels::GPT_5_6_THINKING.select(ChatGPTModels::GPT_5_6_THINKING.efforts[1]);
    assert_eq!(sel.model.as_deref(), Some("gpt-5-6-thinking"));
    assert_eq!(sel.effort.as_deref(), Some("extended"));
    let tier: ModelSelection = Models::High.into();
    assert_eq!(tier.tier, Some(Models::High));
}

#[test]
fn c_backed_helpers_and_stores() {
    let pcm = vec![0u8; 3200];
    let info = inspect_audio(&pcm, "clip.pcm", Some(AudioFormat::Pcm16), 16000, 1).unwrap();
    assert_eq!(info.format, AudioFormat::Pcm16);
    assert_eq!(info.sample_rate_hz, Some(16000));
    assert!((info.duration_seconds.unwrap_or(0.0) - 0.1).abs() < 0.001);

    let links = scan_markdown_links("See [Docs](https://example.com/docs)", 16, 64).unwrap();
    assert_eq!(links.len(), 1);
    assert_eq!(links[0].url, "https://example.com/docs");

    let events_json = format!(
        r#"[{{"kind":{},"text":"https://example.com","metadata_json":"{{\"url\":\"https://example.com\",\"title\":\"Ex\"}}"}},{{"kind":{},"text":"out.txt","metadata_json":"{{\"name\":\"out.txt\",\"mime_type\":\"text/plain\"}}"}}]"#,
        webaiprovider::sys::WP_EVENT_SOURCE_DISCOVERED,
        webaiprovider::sys::WP_EVENT_ARTIFACT_DISCOVERED
    );
    assert!(!extract_sources(&events_json, "", true).unwrap().is_empty());
    let _ = extract_artifacts(&events_json, "[Out](sandbox:/mnt/out.txt)", true).unwrap();
    let _ = extract_file_references(&events_json).unwrap();

    let catalog = r#"[{"id":"gpt-5","name":"GPT 5","efforts":[{"id":"low"},{"id":"high"}]},{"id":"gpt-4o","name":"GPT 4o","efforts":[]}]"#;
    assert!(search_models_json(catalog, "gpt-5", MatchMode::Exact, true)
        .unwrap()
        .contains("gpt-5"));
    assert!(resolve_model_selection_json(catalog, "gpt-5", "high", "")
        .unwrap()
        .contains("gpt-5"));

    let items = r#"[{"id":"1","title":"Alpha"},{"id":"2","title":"Beta"}]"#;
    let filtered = query_items_json(items, "Alph", MatchMode::StartsWith, false, 10).unwrap();
    assert!(filtered.contains("Alpha"));
    assert!(!filtered.contains("Beta"));

    let mut cookies = BTreeMap::new();
    cookies.insert("sso".to_owned(), "tok".to_owned());
    let acc = StoredAccount {
        provider: ProviderType::Grok,
        id: "acc-1".to_owned(),
        name: "Test".to_owned(),
        cookies,
    };

    let mem = MemoryCredentialStore::new();
    mem.save(&acc).unwrap();
    assert_eq!(
        mem.load(ProviderType::Grok, "acc-1").unwrap(),
        Some(acc.clone())
    );
    assert_eq!(mem.list(Some(ProviderType::Grok)).unwrap().len(), 1);
    assert!(mem.delete(ProviderType::Grok, "acc-1").unwrap());
    assert_eq!(mem.load(ProviderType::Grok, "acc-1").unwrap(), None);

    let stamp = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    let path = std::env::temp_dir().join(format!("wp_rust_store_{stamp}.json"));
    let fstore = FileCredentialStore::new(&path);
    fstore.save(&acc).unwrap();
    assert_eq!(fstore.load(ProviderType::Grok, "acc-1").unwrap(), Some(acc));
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let mode = std::fs::metadata(&path).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o600);
    }
    assert!(fstore.delete(ProviderType::Grok, "acc-1").unwrap());
    let _ = std::fs::remove_file(&path);
}
