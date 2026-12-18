//! Public SDK checks isolated from account, browser and transport-dependent tests.
use webaiprovider::*;

#[test]
fn version_cancellation_and_error_contracts() {
    assert_eq!(abi_version(), 2 << 16);
    assert_eq!(unsafe { sys::wp_abi_version() }, abi_version());
    assert_eq!(version_string(), "3.2.0");
    let parent = CancelToken::new().unwrap();
    let child = parent.child().unwrap();
    assert!(!child.is_cancelled());
    parent.cancel();
    assert!(child.is_cancelled());
    assert_eq!(parse_retry_after_ms("4.25", None), Some(4250));
    assert_eq!(
        Responses::from_json("null").unwrap_err().kind,
        ErrorKind::FrameDecode
    );
}

#[test]
fn split_frames_and_compression() {
    let mut sse = SseDecoder::new().unwrap();
    assert!(sse
        .feed(b"\xEF\xBB\xBFevent: delta\r", false)
        .unwrap()
        .is_empty());
    let frames = sse.feed(b"\ndata: hello\n\n", true).unwrap();
    assert_eq!(frames.len(), 1);
    assert_eq!(
        (frames[0].event.as_str(), frames[0].data.as_str()),
        ("delta", "hello")
    );
    let mut decoder = JspbDecoder::new("", 1024, false).unwrap();
    assert!(decoder.feed(b"3\n[", false).unwrap().is_empty());
    assert_eq!(decoder.feed(b"1]\n3\n[2]\n", true).unwrap(), ["[1]", "[2]"]);
    let raw = [42; 256];
    let compressed = lz4_compress(&raw).unwrap();
    assert_eq!(lz4_decompress(&compressed, 1024).unwrap(), raw);
    assert!(lz4_decompress(&compressed, 8).is_err());
}

#[test]
fn synthetic_catalog_audio_and_history() {
    let cfg = AudioConfig::default();
    assert_eq!(cfg.format, AudioFormat::Pcm16);
    assert_eq!(
        (cfg.sample_rate_hz, cfg.channels, cfg.bits_per_sample),
        (16000, 1, 16)
    );
    let catalog = ModelCatalog::from_json(
        r#"{"models":[{"id":"a","title":"First"},{"id":"b","title":"Second"}],"default":"b"}"#
            .into(),
    );
    assert_eq!(catalog.find("").unwrap().id, "b");
    assert_eq!(catalog.find("FIRST").unwrap().id, "a");
    let history = Responses::from_json(r#"{"messages":[{"id":"u","role":"user","text":"one"},{"id":"m","role":"assistant","text":"two"}]}"#).unwrap();
    assert_eq!(history.list().count(), 1);
    assert_eq!(history.get("m").unwrap().text, "two");
}

#[test]
fn local_search_retains_history_order_and_checks_ambiguity() {
    let h = Responses::from_json(
        r#"{"messages":[
        {"id":"u","role":"user","text":"Alpha question"},
        {"id":"m1","role":"assistant","text":"Alpha one"},
        {"id":"m2","role":"assistant","text":"Alpha two"}]}"#,
    )
    .unwrap();
    assert_eq!(
        h.search("alpha", MatchMode::StartsWith)
            .next_back()
            .unwrap()
            .id,
        "m2"
    );
    assert_eq!(h.search("M1", MatchMode::Exact).count(), 1);
    assert_eq!(
        h.search("ONE", MatchMode::EndsWith).next().unwrap().id,
        "m1"
    );
    assert_eq!(h.search("pha", MatchMode::Contains).count(), 2);
    assert_eq!(
        h.single(|_| true).unwrap_err().kind,
        ErrorKind::AmbiguousMatch
    );
    assert!(h.single(|m| m.id == "u").unwrap().is_none());
    assert_eq!(
        h.single(|m| m.id == "m1").unwrap().unwrap().text,
        "Alpha one"
    );
}
