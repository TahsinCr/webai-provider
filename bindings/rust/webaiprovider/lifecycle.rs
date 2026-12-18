//! Provider-neutral, opt-in views on metadata already present in an event history.
use crate::models::json::{self, Value};
use crate::operation::local_error;
use crate::{sys, CancelToken, ResearchSession, Response, Result, StreamEventKind};
use std::time::{Duration, Instant};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Artifact {
    pub id: String,
    pub name: String,
    pub kind: String,
    pub mime_type: String,
    pub download_url: Option<String>,
    pub title: String,
    pub width: Option<u64>,
    pub height: Option<u64>,
    pub content: Option<Vec<u8>>,
}

impl Artifact {
    pub fn read_bytes(&self) -> Result<&[u8]> {
        self.content.as_deref().ok_or_else(|| {
            local_error(
                sys::WP_ERR_CONTENT,
                "content",
                "Artifact has no inline content",
            )
        })
    }
    pub fn read_text(&self) -> Result<&str> {
        std::str::from_utf8(self.read_bytes()?)
            .map_err(|_| local_error(sys::WP_ERR_CONTENT, "content", "Artifact is not UTF-8"))
    }
    /// Never derive a local path from a remote name or replace an existing file.
    pub fn save(&self, path: impl AsRef<std::path::Path>) -> std::io::Result<()> {
        use std::io::Write;
        let bytes = self
            .read_bytes()
            .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))?;
        std::fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(path)?
            .write_all(bytes)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Source {
    pub url: String,
    pub file_id: Option<String>,
    pub snippet: String,
    pub cited: Option<bool>,
    pub title: String,
}

impl Response {
    /// Recover research progress from stream metadata without issuing a request.
    pub fn research_session(&self) -> Option<ResearchSession> {
        use crate::ResearchStatus::*;
        let mut session: Option<ResearchSession> = None;
        for event in &self.events {
            if !matches!(
                event.kind,
                StreamEventKind::ResearchPlanReady | StreamEventKind::ResearchProgress
            ) {
                continue;
            }
            let mut next = ResearchSession::from_json(event.metadata_json.clone());
            if let Some(old) = session.take() {
                if next.session_id.is_empty() || next.session_id == old.session_id {
                    next.session_id = old.session_id;
                    if next.conversation_id.is_empty() {
                        next.conversation_id = old.conversation_id;
                    }
                    if next.title.is_empty() {
                        next.title = old.title;
                    }
                    if next.markdown.is_empty() {
                        next.markdown = old.markdown;
                    }
                }
            }
            if next.session_id.is_empty() {
                continue;
            }
            if next.status.is_empty() {
                next.status = match event.research_status {
                    Planning => "planning",
                    WaitingForApproval => "waiting_for_approval",
                    Running => "running",
                    Paused => "paused",
                    Completed => "completed",
                    Cancelled => "cancelled",
                    Failed => "failed",
                }
                .into();
            }
            session = Some(next);
        }
        session
    }

    pub fn artifact_details(&self) -> Vec<Artifact> {
        let mut out = Vec::new();
        let mut seen = std::collections::HashSet::new();
        let mut add = |out: &mut Vec<Artifact>, v: &Value, name: &str, target: Option<&str>| {
            let url = target
                .or_else(|| field(v, &["download_url", "downloadUrl", "resource_uri", "url"]))
                .or_else(|| v.as_str());
            let content = v.get_str("content");
            if out.len() >= 128
                || (content.is_none() && url.is_some_and(|s| !seen.insert(s.to_owned())))
            {
                return;
            }
            out.push(Artifact {
                id: field(v, &["id", "file_id"]).unwrap_or_default().into(),
                name: field(v, &["name", "file_name", "filename"])
                    .unwrap_or(name)
                    .into(),
                kind: v.get_str("kind").unwrap_or("file").into(),
                title: v.get_str("title").unwrap_or_default().into(),
                width: v.get_u64("width"),
                height: v.get_u64("height"),
                mime_type: field(v, &["mime_type", "mimeType", "media_type", "content_type"])
                    .unwrap_or("application/octet-stream")
                    .into(),
                download_url: url.map(String::from),
                content: content.map(|s| s.as_bytes().to_vec()),
            });
        };
        self.visit_details(
            StreamEventKind::ArtifactDiscovered,
            &["files", "artifacts"],
            |v, name| add(&mut out, v, name, None),
        );
        if out.len() < 128 {
            crate::markdown::links(&self.text, |name, target| {
                if let Some(file) = sandbox_name(target) {
                    let label = clean(if name.is_empty() { &file } else { name }, 200);
                    add(&mut out, &Value::Null, &label, Some(target));
                }
                out.len() < 128
            });
        }
        out
    }

    pub fn source_details(&self) -> Vec<Source> {
        let mut out = Vec::new();
        let mut seen = std::collections::HashSet::new();
        let mut add = |out: &mut Vec<Source>, entry: &Value, fallback: &str, label: &str| {
            if out.len() >= 128 {
                return;
            }
            let v = ["web", "source", "url_citation"]
                .iter()
                .find_map(|k| entry.get(k))
                .unwrap_or(entry);
            let url = field(v, &["url", "uri", "href"])
                .or_else(|| v.as_str())
                .unwrap_or_else(|| {
                    if field(v, &["file_id"]).is_some() {
                        ""
                    } else {
                        fallback
                    }
                });
            let file_id = v.get_str("file_id").filter(|id| {
                url.is_empty()
                    && !id.is_empty()
                    && id.chars().count() <= 256
                    && !id.chars().any(char::is_control)
            });
            if file_id.is_none() && !web_link(url) {
                return;
            }
            if !seen.insert((file_id.is_some(), file_id.unwrap_or(url).to_owned())) {
                return;
            }
            let name = if let Some(id) = file_id {
                field(v, &["title", "filename", "name"]).unwrap_or(id)
            } else {
                field(v, &["title", "name"])
                    .or_else(|| field(entry, &["title"]))
                    .unwrap_or(if label.is_empty() { url } else { label })
            };
            let snippet = if file_id.is_some() {
                None
            } else {
                field(v, &["description", "snippet"])
                    .or_else(|| field(entry, &["description", "snippet"]))
            };
            out.push(Source {
                url: url.into(),
                file_id: file_id.map(String::from),
                title: clean(name, 200),
                snippet: clean(snippet.unwrap_or_default(), 1200),
                cited: v.get_bool("cited"),
            });
        };
        self.visit_details(
            StreamEventKind::SourceDiscovered,
            &[
                "citations",
                "sources",
                "content_references",
                "annotations",
                "items",
                "grouped_webpages",
                "webSearchResults",
                "web_search_results",
                "entries",
            ],
            |v, fallback| add(&mut out, v, fallback, ""),
        );
        if out.len() < 128 {
            crate::markdown::links(&self.text, |name, url| {
                add(&mut out, &Value::Null, url, name);
                out.len() < 128
            });
        }
        out
    }

    fn visit_details(
        &self,
        kind: StreamEventKind,
        keys: &[&str],
        mut add: impl FnMut(&Value, &str),
    ) {
        fn visit(
            v: &Value,
            direct: bool,
            fallback: &str,
            depth: u8,
            budget: &mut usize,
            keys: &[&str],
            add: &mut dyn FnMut(&Value, &str),
        ) {
            if *budget == 0 || depth > 4 {
                return;
            }
            *budget -= 1;
            if let Some(items) = v.as_array() {
                for item in items.iter().take(128) {
                    visit(item, direct, fallback, depth + 1, budget, keys, add);
                }
                return;
            }
            if direct && (v.as_str().is_some() || v.as_object().is_some() || !fallback.is_empty()) {
                add(v, fallback);
            }
            for key in keys {
                if let Some(value) = v.get(key) {
                    if let Some(entries) = value.as_array() {
                        for item in entries.iter().take(128) {
                            visit(item, true, "", depth + 1, budget, keys, add);
                        }
                    } else {
                        visit(value, true, "", depth + 1, budget, keys, add);
                    }
                }
            }
            for key in [
                "search_result_groups",
                "metadata",
                "native",
                "content",
                "candidate",
                "grounding_metadata",
                "groundingMetadata",
            ] {
                if let Some(value) = v.get(key) {
                    visit(value, false, "", depth + 1, budget, keys, add);
                }
            }
            if keys.contains(&"citations") {
                for key in ["grounding_chunks", "groundingChunks"] {
                    if let Some(entries) = v.get(key).and_then(Value::as_array) {
                        for item in entries.iter().take(128) {
                            if *budget == 0 {
                                return;
                            }
                            *budget -= 1;
                            add(item, "");
                        }
                    }
                }
            }
        }
        let mut budget = 2048;
        for ev in &self.events {
            if budget == 0 {
                break;
            }
            let direct = ev.kind == kind;
            if !direct && ev.kind != StreamEventKind::ResponsePartsResolved {
                continue;
            }
            let value = json::parse(&ev.metadata_json).unwrap_or(Value::Null);
            visit(
                &value,
                direct,
                if direct { &ev.text } else { "" },
                0,
                &mut budget,
                keys,
                &mut add,
            );
        }
    }
}

/// A validated HTTP(S) reference. No implicit download or local file access.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FileReference {
    pub url: String,
    pub name: String,
    pub message_id: Option<String>,
    pub media_type: Option<String>,
    pub size_bytes: Option<u64>,
}

#[derive(Default)]
struct Files {
    items: Vec<FileReference>,
    seen: std::collections::HashSet<String>,
    visited: usize,
}

fn link_name(url: &str) -> String {
    let path = url
        .split_once("://")
        .unwrap()
        .1
        .split(['?', '#'])
        .next()
        .unwrap_or_default();
    decoded_path(path, false)
        .unwrap_or_default()
        .rsplit('/')
        .next()
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| path.split('/').next().unwrap_or("File"))
        .to_owned()
}

fn sandbox_name(url: &str) -> Option<String> {
    let raw = url
        .strip_prefix("sandbox:/mnt/data/")?
        .split(['?', '#'])
        .next()?;
    let path = decoded_path(raw, true)?;
    if path.chars().any(|c| c.is_control() || c == '\\')
        || path.split('/').any(|s| matches!(s, "" | "." | ".."))
    {
        return None;
    }
    path.rsplit('/').next().map(str::to_owned)
}

fn decoded_path(path: &str, strict: bool) -> Option<String> {
    let mut bytes = Vec::new();
    let mut it = path.as_bytes();
    while let Some((&head, rest)) = it.split_first() {
        if head == b'%' && rest.len() >= 2 {
            if let (Some(a), Some(b)) = (
                (rest[0] as char).to_digit(16),
                (rest[1] as char).to_digit(16),
            ) {
                bytes.push((a * 16 + b) as u8);
                it = &rest[2..];
                continue;
            }
        }
        if strict && head == b'%' {
            return None;
        }
        bytes.push(head);
        it = rest;
    }
    if strict {
        String::from_utf8(bytes).ok()
    } else {
        Some(String::from_utf8_lossy(&bytes).into_owned())
    }
}

impl Files {
    fn full(&self) -> bool {
        self.visited >= 2048 || self.items.len() >= 128
    }

    fn add(&mut self, v: &Value, owner: Option<&str>) {
        let native = v.get("metadata").and_then(|m| m.get("native"));
        let value = |key: &str| v.get(key).or_else(|| native?.get(key));
        let text = |keys: &[&str]| {
            keys.iter()
                .find_map(|key| value(key)?.as_str().filter(|s| !s.is_empty()))
        };
        let Some(url) = text(&[
            "download_url",
            "remote_url",
            "file_path",
            "path",
            "url",
            "asset_pointer",
        ]) else {
            return;
        };
        if !web_link(url) || !self.seen.insert(url.into()) {
            return;
        }
        let name = text(&["name", "file_name", "filename"])
            .map(String::from)
            .unwrap_or_else(|| link_name(url));
        let media_type = text(&["media_type", "mime_type", "content_type"])
            .filter(|mime| {
                let valid = |s: &str| {
                    !s.is_empty()
                        && s.bytes()
                            .all(|b| b.is_ascii_alphanumeric() || b"_!#$&^.+-".contains(&b))
                };
                mime.split_once('/')
                    .is_some_and(|(a, b)| valid(a) && valid(b))
            })
            .map(|s| s.chars().take(120).collect());
        let size_bytes = match value("size_bytes").or_else(|| value("size")) {
            Some(Value::Number(n))
                if (0.0..=9007199254740991.0).contains(n) && n.fract() == 0.0 =>
            {
                Some(*n as u64)
            }
            _ => None,
        };
        self.items.push(FileReference {
            url: url.into(),
            name: clean(&name, 200),
            media_type,
            size_bytes,
            message_id: text(&["message_id"])
                .or(owner)
                .filter(|s| !s.is_empty() && s.chars().count() <= 256)
                .map(String::from),
        });
    }

    fn visit<'a>(
        &mut self,
        v: &'a Value,
        resource: bool,
        mut owner: Option<&'a str>,
        depth: usize,
    ) {
        if depth > 7 || self.full() {
            return;
        }
        self.visited += 1;
        if let Some(items) = v.as_array() {
            for item in items.iter().take(128) {
                self.visit(item, resource, owner, depth + 1);
            }
            return;
        }
        if v.get("role").is_some() || v.get("author").is_some() {
            owner = v.get_str("id").or(owner);
        }
        if resource || field(v, &["file_path", "download_url", "asset_pointer"]).is_some() {
            self.add(v, owner);
        }
        if let Some(child) = v.get("text") {
            self.visit(child, false, owner, depth + 1);
        }
        for key in [
            "files",
            "resources",
            "attachments",
            "artifacts",
            "resource",
            "file",
            "output_files",
            "files_metadata",
        ] {
            if let Some(child) = v.get(key) {
                self.visit(child, true, owner, depth + 1);
            }
        }
        for key in [
            "metadata",
            "native",
            "native_message",
            "content",
            "parts",
            "value",
        ] {
            if let Some(child) = v.get(key) {
                self.visit(child, false, owner, depth + 1);
            }
        }
    }
}

impl Response {
    pub fn file_references(&self) -> Vec<FileReference> {
        let mut files = Files::default();
        for ev in &self.events {
            if files.full() {
                break;
            }
            if ev.metadata_json.is_empty() {
                continue;
            }
            if let Some(root) = json::parse(&ev.metadata_json) {
                files.visit(
                    &root,
                    ev.kind == StreamEventKind::ArtifactDiscovered,
                    root.get_str("message_id"),
                    0,
                );
            }
        }
        files.items
    }
}

fn field<'a>(v: &'a Value, keys: &[&str]) -> Option<&'a str> {
    keys.iter()
        .find_map(|k| v.get_str(k).filter(|s| !s.is_empty()))
}

fn clean(value: &str, limit: usize) -> String {
    let mut text = String::new();
    let mut space = false;
    let mut remaining = limit;
    for c in value.chars().filter(|c| !c.is_ascii_control()) {
        if c.is_whitespace() {
            space = !text.is_empty();
            continue;
        }
        if space {
            text.push(' ');
            space = false;
            remaining -= 1;
            if remaining == 0 {
                break;
            }
        }
        text.push(c);
        remaining -= 1;
        if remaining == 0 {
            break;
        }
    }
    text
}

fn web_link(url: &str) -> bool {
    let Some((scheme, rest)) = url.split_once("://") else {
        return false;
    };
    let host = rest.split(['/', '?', '#']).next().unwrap_or_default();
    if url.len() > 8192
        || !(scheme.eq_ignore_ascii_case("http") || scheme.eq_ignore_ascii_case("https"))
        || host.is_empty()
        || host.contains(['@', '<', '>', '^', '|'])
        || url
            .chars()
            .any(|c| c.is_control() || c.is_whitespace() || c == '\\')
    {
        return false;
    }
    let port = if let Some(ip) = host.strip_prefix('[') {
        let Some((addr, tail)) = ip.split_once(']') else {
            return false;
        };
        if addr.parse::<std::net::Ipv6Addr>().is_err() {
            return false;
        }
        tail
    } else {
        let end = host.find(':').unwrap_or(host.len());
        if end == 0 || host[..end].contains(['[', ']']) {
            return false;
        }
        &host[end..]
    };
    port.is_empty()
        || port.strip_prefix(':').is_some_and(|s| {
            s.is_empty() || (s.bytes().all(|c| c.is_ascii_digit()) && s.parse::<u16>().is_ok())
        })
}

impl ResearchSession {
    pub fn is_pending(&self) -> bool {
        matches!(self.status.as_str(), "planning" | "running")
    }
}

// A wait observes one session. It cannot approve plans or cancel a remote session.
pub(crate) fn wait_research(
    mut current: ResearchSession,
    interval: Duration,
    timeout: Duration,
    token: Option<&CancelToken>,
    mut poll: impl FnMut(&ResearchSession) -> Result<ResearchSession>,
) -> Result<ResearchSession> {
    if interval.is_zero() {
        return Err(local_error(
            sys::WP_ERR_INVALID_ARG,
            "invalid_arg",
            "Expected a positive polling interval",
        ));
    }
    let start = Instant::now();
    let check = || {
        if token.is_some_and(CancelToken::is_cancelled) {
            return Err(local_error(
                sys::WP_ERR_CANCELLED,
                "cancelled",
                "Research wait cancelled",
            ));
        }
        let remaining = timeout.saturating_sub(start.elapsed());
        if remaining.is_zero() {
            return Err(local_error(
                sys::WP_ERR_INVALID_STATE,
                "research_timeout",
                "Research deadline exceeded",
            ));
        }
        Ok(remaining)
    };
    while current.is_pending() {
        check()?;
        if current.session_id.is_empty() {
            return Err(local_error(
                sys::WP_ERR_INVALID_ARG,
                "invalid_arg",
                "Research session ID required",
            ));
        }
        let mut next = poll(&current)?;
        check()?;
        if next.session_id.is_empty() {
            next.session_id = current.session_id;
        } else if next.session_id != current.session_id {
            return Err(local_error(
                sys::WP_ERR_PROVIDER,
                "invalid_session",
                "Research session ID changed",
            ));
        }
        if next.conversation_id.is_empty() {
            next.conversation_id = current.conversation_id;
        }
        current = next;
        if current.is_pending() {
            let since = Instant::now();
            while since.elapsed() < interval {
                let remaining = check()?.min(interval.saturating_sub(since.elapsed()));
                std::thread::sleep(if token.is_some() {
                    remaining.min(Duration::from_millis(25))
                } else {
                    remaining
                });
            }
        }
    }
    Ok(current)
}
