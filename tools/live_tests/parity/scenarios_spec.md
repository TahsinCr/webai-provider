# Canonical 4-Language Full-Path API Parity Specification

Every Stage 2 parity runner (`c`, `python`, `rust`, `node`) exercises the **full real stack**:

```text
Binding -> C ABI / N-API / FFI -> C++ Provider Engine -> Decoders -> libcurl -> wp_replay_server (127.0.0.1)
```

No real cookies or internet requests are ever used in Stage 2.

## Canonical Checks (per provider)
1. **`client.open`**: Create account with dummy policy-valid cookie, set `origin_override = "http://127.0.0.1:<port>"` and `allow_private_ips = true`, open session, verify non-zero capabilities.
2. **`models.list`**: Call model catalog refresh and confirm >= 1 model returned with non-empty `id`.
3. **`chats.list`**: Call chat metadata list and confirm call succeeds cleanly.
4. **`projects.list`**: Call project metadata list and confirm call succeeds cleanly.
5. **`audio.limits`**: Read provider audio capabilities/limits JSON.
6. **`audio.inspect`**: Inspect `fixtures/audio/sample_en.wav` via the binding's native audio inspector and confirm `wav` + positive sample rate.
7. **`audio.validate`**: Validate `fixtures/audio/sample_en.wav` via the binding's native `wp_audio_validate` / `wp_audio_validate_for_provider` helper against the provider's formats and limits.
8. **`messages.send_stream`**: Send a temporary message against `wp_replay_server` (replaying recorded SSE/JSPB chunks with 0 remote requests) and confirm non-empty streamed text + clean terminal completion.
9. **`projects.att_404_fallback`**: On ChatGPT fault mode, call `list_attachments("proj_fb")` where `/gizmos/proj_fb/files` returns `404` and `/gizmos/proj_fb` embeds `files: [{id: "file_fb_1"}]`; confirm >= 1 attachment with id `file_fb_1` is returned identically across all 4 languages.
10. **`errors.not_found`**: Request a missing resource (`fault_404`) and confirm typed `RemoteNotFound` error.
11. **`errors.unsupported_501`**: Request `fault_501` and confirm typed `UnsupportedOperation` error.
12. **`client.close`**: Clean shutdown with zero leaked handles.

## Canonical JSON Output Schema (stdout, 1 JSON line per runner)
```json
{"binding":"c","provider":"chatgpt","passed":5,"failed":0,"checks":[{"name":"client.open","ok":true,"ms":1}]}
```
