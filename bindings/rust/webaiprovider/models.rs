//! Strongly-typed domain models and zero-dependency JSON extraction for the Rust SDK.

use std::collections::BTreeMap;

use crate::stream::{StreamEvent, StreamEventKind, TimingSnapshot};
use crate::sys;

/// Message action kind for [`crate::ChatSendOptions`] and [`crate::AsyncChatSendOptions`].
#[derive(Debug, Copy, Clone, Default, PartialEq, Eq, Hash)]
pub enum MessageAction {
    #[default]
    Send,
    Edit,
    Retry,
}

impl MessageAction {
    pub fn to_raw(self) -> sys::wp_message_action_t {
        match self {
            Self::Send => sys::WP_ACTION_SEND,
            Self::Edit => sys::WP_ACTION_EDIT,
            Self::Retry => sys::WP_ACTION_RETRY,
        }
    }
}

/// Aggregated response produced by collecting a chat stream.
#[derive(Debug, Clone, Default)]
pub struct Response {
    pub text: String,
    pub thinking: String,
    pub chat_id: Option<String>,
    pub sources: Vec<String>,
    pub artifacts: Vec<StreamEvent>,
    pub tool_events: Vec<StreamEvent>,
    pub timing: Option<TimingSnapshot>,
    pub events: Vec<StreamEvent>,
}

impl Response {
    /// Build a [`Response`] by aggregating all events from a completed stream.
    pub fn from_events(events: Vec<StreamEvent>, timing: Option<TimingSnapshot>) -> Self {
        let mut out = Self {
            timing,
            ..Default::default()
        };
        for ev in &events {
            if out.chat_id.is_none() && !ev.metadata_json.is_empty() {
                if let Some(val) = json::parse(&ev.metadata_json) {
                    if let Some(cid) = val
                        .get_str("conversation_id")
                        .or_else(|| val.get_str("chat_id"))
                        .or_else(|| val.get_str("id"))
                    {
                        if !cid.is_empty() {
                            out.chat_id = Some(cid.to_owned());
                        }
                    }
                }
            }
            match ev.kind {
                StreamEventKind::ThinkingDelta => out.thinking.push_str(&ev.text),
                StreamEventKind::ThinkingReplace => out.thinking = ev.text.clone(),
                StreamEventKind::OutputDelta => out.text.push_str(&ev.text),
                StreamEventKind::OutputReplace => out.text = ev.text.clone(),
                StreamEventKind::SourceDiscovered => {
                    if !ev.metadata_json.is_empty() {
                        out.sources.push(ev.metadata_json.clone());
                    } else if !ev.text.is_empty() {
                        out.sources.push(ev.text.clone());
                    }
                }
                StreamEventKind::ArtifactDiscovered => out.artifacts.push(ev.clone()),
                StreamEventKind::ToolEvent => out.tool_events.push(ev.clone()),
                _ => {}
            }
        }
        out.events = events;
        out
    }
}

/// Binary resource downloaded via [`crate::ChatsView::download_resource`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DownloadedResource {
    pub bytes: Vec<u8>,
    pub mime_type: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ChatSummary {
    pub id: String,
    pub title: String,
    pub project_id: Option<String>,
    pub raw_json: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ChatPage {
    pub items: Vec<ChatSummary>,
    pub next_cursor: Option<String>,
    pub raw_json: String,
}

impl ChatPage {
    pub fn from_json(raw: String) -> Self {
        let mut items = Vec::new();
        let mut next_cursor = None;
        if let Some(val) = json::parse(&raw) {
            next_cursor = val
                .get_str("cursor")
                .or_else(|| val.get_str("next_cursor"))
                .filter(|s| !s.is_empty())
                .map(str::to_owned);
            let arr = val
                .get("items")
                .or_else(|| val.get("conversations"))
                .and_then(json::Value::as_array)
                .or_else(|| val.as_array());
            if let Some(list) = arr {
                for entry in list {
                    let id = entry
                        .get_str("id")
                        .or_else(|| entry.get_str("uuid"))
                        .or_else(|| entry.get_str("conversationId"))
                        .or_else(|| entry.get_str("conversation_id"))
                        .unwrap_or("")
                        .to_owned();
                    let title = entry
                        .get_str("title")
                        .or_else(|| entry.get_str("name"))
                        .unwrap_or("")
                        .to_owned();
                    let project_id = entry
                        .get_str("project_id")
                        .or_else(|| entry.get_str("project_uuid"))
                        .or_else(|| entry.get_str("workspaceId"))
                        .filter(|s| !s.is_empty())
                        .map(str::to_owned);
                    if !id.is_empty() {
                        items.push(ChatSummary {
                            id,
                            title,
                            project_id,
                            raw_json: entry.to_json_string(),
                        });
                    }
                }
            }
        }
        Self {
            items,
            next_cursor,
            raw_json: raw,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ModelInfo {
    pub id: String,
    pub title: String,
    pub raw_json: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ModelCatalog {
    pub models: Vec<ModelInfo>,
    pub default_model: Option<String>,
    pub raw_json: String,
}

impl ModelCatalog {
    pub fn from_json(raw: String) -> Self {
        let mut models = Vec::new();
        let mut default_model = None;
        if let Some(val) = json::parse(&raw) {
            default_model = val
                .get_str("default_model")
                .or_else(|| val.get_str("default"))
                .filter(|s| !s.is_empty())
                .map(str::to_owned);
            let arr = val
                .get("models")
                .and_then(json::Value::as_array)
                .or_else(|| val.as_array());
            if let Some(list) = arr {
                for entry in list {
                    let id = entry
                        .get_str("slug")
                        .or_else(|| entry.get_str("id"))
                        .or_else(|| entry.get_str("name"))
                        .unwrap_or("")
                        .to_owned();
                    let title = entry
                        .get_str("title")
                        .or_else(|| entry.get_str("name"))
                        .unwrap_or(&id)
                        .to_owned();
                    if !id.is_empty() {
                        models.push(ModelInfo {
                            id,
                            title,
                            raw_json: entry.to_json_string(),
                        });
                    }
                }
            }
        }
        if default_model.is_none() {
            default_model = models.first().map(|m| m.id.clone());
        }
        Self {
            models,
            default_model,
            raw_json: raw,
        }
    }

    /// Case-insensitive lookup by exact ID, title, or substring match.
    pub fn find(&self, query: &str) -> Option<&ModelInfo> {
        let q = query.trim().to_ascii_lowercase();
        if q.is_empty() {
            return self
                .default_model
                .as_deref()
                .and_then(|d| self.models.iter().find(|m| m.id == d))
                .or_else(|| self.models.first());
        }
        self.models
            .iter()
            .find(|m| m.id.to_ascii_lowercase() == q || m.title.to_ascii_lowercase() == q)
            .or_else(|| {
                self.models.iter().find(|m| {
                    m.id.to_ascii_lowercase().contains(&q)
                        || m.title.to_ascii_lowercase().contains(&q)
                })
            })
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ProjectInfo {
    pub id: String,
    pub name: String,
    pub instructions: String,
    pub raw_json: String,
}

impl ProjectInfo {
    pub fn from_json(raw: String) -> Self {
        let mut id = String::new();
        let mut name = String::new();
        let mut instructions = String::new();
        if let Some(val) = json::parse(&raw) {
            id = val
                .get_str("id")
                .or_else(|| val.get_str("uuid"))
                .or_else(|| val.get_str("workspaceId"))
                .unwrap_or("")
                .to_owned();
            name = val
                .get_str("name")
                .or_else(|| val.get_str("title"))
                .unwrap_or("")
                .to_owned();
            instructions = val
                .get_str("instructions")
                .or_else(|| val.get_str("prompt_template"))
                .or_else(|| val.get_str("customInstructions"))
                .unwrap_or("")
                .to_owned();
        }
        Self {
            id,
            name,
            instructions,
            raw_json: raw,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ProjectPage {
    pub items: Vec<ProjectInfo>,
    pub next_cursor: Option<String>,
    pub raw_json: String,
}

impl ProjectPage {
    pub fn from_json(raw: String) -> Self {
        let mut items = Vec::new();
        let mut next_cursor = None;
        if let Some(val) = json::parse(&raw) {
            next_cursor = val
                .get_str("cursor")
                .or_else(|| val.get_str("next_cursor"))
                .filter(|s| !s.is_empty())
                .map(str::to_owned);
            let arr = val
                .get("items")
                .or_else(|| val.get("workspaces"))
                .or_else(|| val.get("projects"))
                .and_then(json::Value::as_array)
                .or_else(|| val.as_array());
            if let Some(list) = arr {
                for entry in list {
                    let info = ProjectInfo::from_json(entry.to_json_string());
                    if !info.id.is_empty() {
                        items.push(info);
                    }
                }
            }
        }
        Self {
            items,
            next_cursor,
            raw_json: raw,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AttachmentInfo {
    pub id: String,
    pub name: String,
    pub mime_type: String,
    pub raw_json: String,
}

impl AttachmentInfo {
    pub fn from_json(raw: String) -> Self {
        let mut id = String::new();
        let mut name = String::new();
        let mut mime_type = String::new();
        if let Some(val) = json::parse(&raw) {
            id = val
                .get_str("id")
                .or_else(|| val.get_str("uuid"))
                .or_else(|| val.get_str("file_id"))
                .unwrap_or("")
                .to_owned();
            name = val
                .get_str("name")
                .or_else(|| val.get_str("file_name"))
                .or_else(|| val.get_str("fileName"))
                .unwrap_or("")
                .to_owned();
            mime_type = val
                .get_str("mime_type")
                .or_else(|| val.get_str("mimeType"))
                .unwrap_or("")
                .to_owned();
        }
        Self {
            id,
            name,
            mime_type,
            raw_json: raw,
        }
    }

    pub fn list_from_json(raw: &str) -> Vec<Self> {
        let mut out = Vec::new();
        if let Some(val) = json::parse(raw) {
            let arr = val
                .get("files")
                .or_else(|| val.get("items"))
                .or_else(|| val.get("docs"))
                .and_then(json::Value::as_array)
                .or_else(|| val.as_array());
            if let Some(list) = arr {
                for entry in list {
                    out.push(Self::from_json(entry.to_json_string()));
                }
            }
        }
        out
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AudioLimits {
    pub provider: String,
    pub default_sample_rate: u32,
    pub default_channels: u32,
    pub supports_live_stream: bool,
    pub supported_formats: Vec<String>,
    pub raw_json: String,
}

impl AudioLimits {
    pub fn from_json(raw: String) -> Self {
        let mut provider = String::new();
        let mut default_sample_rate = 16000;
        let mut default_channels = 1;
        let mut supports_live_stream = false;
        let mut supported_formats = Vec::new();
        if let Some(val) = json::parse(&raw) {
            if let Some(p) = val.get_str("provider") {
                provider = p.to_owned();
            }
            if let Some(sr) = val.get_u64("default_sample_rate") {
                default_sample_rate = sr as u32;
            }
            if let Some(ch) = val.get_u64("default_channels") {
                default_channels = ch as u32;
            }
            if let Some(live) = val.get_bool("supports_live_stream") {
                supports_live_stream = live;
            }
            if let Some(arr) = val.get("supported_formats").and_then(json::Value::as_array) {
                for item in arr {
                    if let Some(s) = item.as_str() {
                        supported_formats.push(s.to_owned());
                    }
                }
            }
        }
        Self {
            provider,
            default_sample_rate,
            default_channels,
            supports_live_stream,
            supported_formats,
            raw_json: raw,
        }
    }
}

/// Attachment input passed in [`crate::ChatSendOptions`] or [`crate::AsyncChatSendOptions`].
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct AttachmentInput {
    pub path: Option<String>,
    pub name: Option<String>,
    pub mime_type: Option<String>,
    pub data: Option<Vec<u8>>,
}

impl AttachmentInput {
    pub fn from_path(path: impl Into<String>) -> Self {
        Self {
            path: Some(path.into()),
            ..Default::default()
        }
    }

    pub fn from_bytes(
        name: impl Into<String>,
        data: impl Into<Vec<u8>>,
        mime_type: Option<&str>,
    ) -> Self {
        Self {
            name: Some(name.into()),
            mime_type: mime_type.map(str::to_owned),
            data: Some(data.into()),
            ..Default::default()
        }
    }
}

#[derive(Debug, Copy, Clone, Default, PartialEq, Eq, Hash)]
pub enum AudioFormat {
    #[default]
    Pcm16,
    Wav,
    Opus,
    WebmOpus,
    OggVorbis,
    Mp4Aac,
    Unknown,
}

impl AudioFormat {
    pub fn to_raw(self) -> sys::wp_audio_format_t {
        match self {
            Self::Unknown => sys::WP_AUDIO_UNKNOWN,
            Self::Pcm16 => sys::WP_AUDIO_PCM16,
            Self::Wav => sys::WP_AUDIO_WAV,
            Self::Opus => sys::WP_AUDIO_OPUS,
            Self::WebmOpus => sys::WP_AUDIO_WEBM_OPUS,
            Self::OggVorbis => sys::WP_AUDIO_OGG_VORBIS,
            Self::Mp4Aac => sys::WP_AUDIO_MP4_AAC,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AudioConfig {
    pub format: AudioFormat,
    pub sample_rate_hz: u32,
    pub channels: u16,
    pub bits_per_sample: u16,
    pub language_hint: Option<String>,
}

impl Default for AudioConfig {
    fn default() -> Self {
        Self {
            format: AudioFormat::Pcm16,
            sample_rate_hz: 16000,
            channels: 1,
            bits_per_sample: 16,
            language_hint: None,
        }
    }
}

#[derive(Debug, Copy, Clone, PartialEq, Eq, Hash)]
pub enum TranscriptionEventKind {
    SessionStarted,
    SpeechStarted,
    SpeechStopped,
    Partial,
    Final,
    Done,
    Warning,
    Error,
}

impl TranscriptionEventKind {
    pub fn from_raw(raw: sys::wp_transcription_event_kind_t) -> Self {
        match raw {
            sys::WP_TRANSCRIBE_SESSION_STARTED => Self::SessionStarted,
            sys::WP_TRANSCRIBE_SPEECH_STARTED => Self::SpeechStarted,
            sys::WP_TRANSCRIBE_SPEECH_STOPPED => Self::SpeechStopped,
            sys::WP_TRANSCRIBE_PARTIAL => Self::Partial,
            sys::WP_TRANSCRIBE_FINAL => Self::Final,
            sys::WP_TRANSCRIBE_DONE => Self::Done,
            sys::WP_TRANSCRIBE_WARNING => Self::Warning,
            _ => Self::Error,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TranscriptionEvent {
    pub kind: TranscriptionEventKind,
    pub text: String,
    pub utterance_id: String,
    pub language: String,
    pub error_message: String,
    pub is_final: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TranscriptionResult {
    pub text: String,
    pub provider: String,
    pub language: Option<String>,
    pub raw_json: String,
}

impl TranscriptionResult {
    pub fn from_json(raw: String) -> Self {
        let mut text = String::new();
        let mut provider = String::new();
        let mut language = None;
        if let Some(val) = json::parse(&raw) {
            if let Some(t) = val.get_str("text") {
                text = t.to_owned();
            }
            if let Some(p) = val.get_str("provider") {
                provider = p.to_owned();
            }
            language = val
                .get_str("language")
                .filter(|s| !s.is_empty())
                .map(str::to_owned);
        }
        Self {
            text,
            provider,
            language,
            raw_json: raw,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AccountInfo {
    pub raw_json: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ProjectOptions {
    pub fields: Vec<String>,
    pub remove_sources: bool,
    pub raw_json: String,
}

impl ProjectOptions {
    pub fn from_json(raw: String) -> Self {
        let mut fields = Vec::new();
        let mut remove_sources = false;
        if let Some(val) = json::parse(&raw) {
            if let Some(arr) = val.get("fields").and_then(json::Value::as_array) {
                for item in arr {
                    if let Some(s) = item.as_str() {
                        fields.push(s.to_owned());
                    }
                }
            }
            remove_sources = val.get_bool("remove_sources").unwrap_or(false);
        }
        Self {
            fields,
            remove_sources,
            raw_json: raw,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ResearchSession {
    pub status: String,
    pub session_id: String,
    pub conversation_id: String,
    pub title: String,
    pub markdown: String,
    pub raw_json: String,
}

impl ResearchSession {
    pub fn from_json(raw: String) -> Self {
        let mut status = String::new();
        let mut session_id = String::new();
        let mut conversation_id = String::new();
        let mut title = String::new();
        let mut markdown = String::new();
        if let Some(val) = json::parse(&raw) {
            if let Some(s) = val.get_str("status") {
                status = s.to_owned();
            }
            if let Some(sid) = val.get_str("session_id") {
                session_id = sid.to_owned();
            }
            if let Some(cid) = val.get_str("conversation_id") {
                conversation_id = cid.to_owned();
            }
            if let Some(t) = val.get_str("title") {
                title = t.to_owned();
            }
            if let Some(md) = val.get_str("markdown") {
                markdown = md.to_owned();
            }
        }
        Self {
            status,
            session_id,
            conversation_id,
            title,
            markdown,
            raw_json: raw,
        }
    }
}

/// Minimal zero-dependency JSON parser and serializer used by typed SDK models and stores.
pub(crate) mod json {
    use super::BTreeMap;

    #[derive(Debug, Clone, PartialEq)]
    pub enum Value {
        Null,
        Bool(bool),
        Number(f64),
        String(String),
        Array(Vec<Value>),
        Object(BTreeMap<String, Value>),
    }

    impl Value {
        pub fn get(&self, key: &str) -> Option<&Value> {
            match self {
                Self::Object(map) => map.get(key),
                _ => None,
            }
        }

        pub fn get_str(&self, key: &str) -> Option<&str> {
            self.get(key).and_then(Self::as_str)
        }

        pub fn get_u64(&self, key: &str) -> Option<u64> {
            match self.get(key) {
                Some(Self::Number(n)) if *n >= 0.0 => Some(*n as u64),
                _ => None,
            }
        }

        pub fn get_bool(&self, key: &str) -> Option<bool> {
            match self.get(key) {
                Some(Self::Bool(b)) => Some(*b),
                _ => None,
            }
        }

        pub fn as_str(&self) -> Option<&str> {
            match self {
                Self::String(s) => Some(s.as_str()),
                _ => None,
            }
        }

        pub fn as_array(&self) -> Option<&[Value]> {
            match self {
                Self::Array(v) => Some(v.as_slice()),
                _ => None,
            }
        }

        pub fn as_object(&self) -> Option<&BTreeMap<String, Value>> {
            match self {
                Self::Object(m) => Some(m),
                _ => None,
            }
        }

        pub fn to_json_string(&self) -> String {
            let mut out = String::new();
            write_value(self, &mut out);
            out
        }
    }

    pub fn escape_string(s: &str, out: &mut String) {
        out.push('"');
        for ch in s.chars() {
            match ch {
                '"' => out.push_str("\\\""),
                '\\' => out.push_str("\\\\"),
                '\n' => out.push_str("\\n"),
                '\r' => out.push_str("\\r"),
                '\t' => out.push_str("\\t"),
                c if (c as u32) < 0x20 => {
                    out.push_str(&format!("\\u{:04x}", c as u32));
                }
                c => out.push(c),
            }
        }
        out.push('"');
    }

    fn write_value(val: &Value, out: &mut String) {
        match val {
            Value::Null => out.push_str("null"),
            Value::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
            Value::Number(n) => {
                if n.fract() == 0.0 && *n >= (i64::MIN as f64) && *n <= (i64::MAX as f64) {
                    out.push_str(&(*n as i64).to_string());
                } else {
                    out.push_str(&n.to_string());
                }
            }
            Value::String(s) => escape_string(s, out),
            Value::Array(arr) => {
                out.push('[');
                for (i, item) in arr.iter().enumerate() {
                    if i > 0 {
                        out.push(',');
                    }
                    write_value(item, out);
                }
                out.push(']');
            }
            Value::Object(map) => {
                out.push('{');
                for (i, (k, v)) in map.iter().enumerate() {
                    if i > 0 {
                        out.push(',');
                    }
                    escape_string(k, out);
                    out.push(':');
                    write_value(v, out);
                }
                out.push('}');
            }
        }
    }

    struct Parser<'a> {
        bytes: &'a [u8],
        pos: usize,
    }

    impl<'a> Parser<'a> {
        fn skip_ws(&mut self) {
            while self.pos < self.bytes.len() && self.bytes[self.pos].is_ascii_whitespace() {
                self.pos += 1;
            }
        }

        fn peek(&self) -> Option<u8> {
            self.bytes.get(self.pos).copied()
        }

        fn parse_value(&mut self) -> Option<Value> {
            self.skip_ws();
            match self.peek()? {
                b'n' => self.consume(b"null").then_some(Value::Null),
                b't' => self.consume(b"true").then_some(Value::Bool(true)),
                b'f' => self.consume(b"false").then_some(Value::Bool(false)),
                b'"' => self.parse_string().map(Value::String),
                b'[' => self.parse_array(),
                b'{' => self.parse_object(),
                b'-' | b'0'..=b'9' => self.parse_number(),
                _ => None,
            }
        }

        fn consume(&mut self, lit: &[u8]) -> bool {
            if self.bytes[self.pos..].starts_with(lit) {
                self.pos += lit.len();
                true
            } else {
                false
            }
        }

        fn parse_string(&mut self) -> Option<String> {
            if self.peek()? != b'"' {
                return None;
            }
            self.pos += 1;
            let mut out = String::new();
            while self.pos < self.bytes.len() {
                let b = self.bytes[self.pos];
                if b == b'"' {
                    self.pos += 1;
                    return Some(out);
                }
                if b == b'\\' {
                    self.pos += 1;
                    let esc = *self.bytes.get(self.pos)?;
                    self.pos += 1;
                    match esc {
                        b'"' => out.push('"'),
                        b'\\' => out.push('\\'),
                        b'/' => out.push('/'),
                        b'b' => out.push('\u{0008}'),
                        b'f' => out.push('\u{000C}'),
                        b'n' => out.push('\n'),
                        b'r' => out.push('\r'),
                        b't' => out.push('\t'),
                        b'u' => {
                            let hex = std::str::from_utf8(self.bytes.get(self.pos..self.pos + 4)?)
                                .ok()?;
                            let code = u32::from_str_radix(hex, 16).ok()?;
                            self.pos += 4;
                            if let Some(ch) = char::from_u32(code) {
                                out.push(ch);
                            }
                        }
                        _ => return None,
                    }
                } else {
                    let start = self.pos;
                    while self.pos < self.bytes.len()
                        && self.bytes[self.pos] != b'"'
                        && self.bytes[self.pos] != b'\\'
                    {
                        self.pos += 1;
                    }
                    let slice = std::str::from_utf8(&self.bytes[start..self.pos]).ok()?;
                    out.push_str(slice);
                }
            }
            None
        }

        fn parse_number(&mut self) -> Option<Value> {
            let start = self.pos;
            if self.peek() == Some(b'-') {
                self.pos += 1;
            }
            while self.pos < self.bytes.len()
                && matches!(
                    self.bytes[self.pos],
                    b'0'..=b'9' | b'.' | b'e' | b'E' | b'+' | b'-'
                )
            {
                self.pos += 1;
            }
            let s = std::str::from_utf8(&self.bytes[start..self.pos]).ok()?;
            s.parse::<f64>().ok().map(Value::Number)
        }

        fn parse_array(&mut self) -> Option<Value> {
            self.pos += 1;
            let mut items = Vec::new();
            self.skip_ws();
            if self.peek() == Some(b']') {
                self.pos += 1;
                return Some(Value::Array(items));
            }
            loop {
                items.push(self.parse_value()?);
                self.skip_ws();
                match self.peek()? {
                    b',' => self.pos += 1,
                    b']' => {
                        self.pos += 1;
                        return Some(Value::Array(items));
                    }
                    _ => return None,
                }
            }
        }

        fn parse_object(&mut self) -> Option<Value> {
            self.pos += 1;
            let mut map = BTreeMap::new();
            self.skip_ws();
            if self.peek() == Some(b'}') {
                self.pos += 1;
                return Some(Value::Object(map));
            }
            loop {
                self.skip_ws();
                let key = self.parse_string()?;
                self.skip_ws();
                if self.peek()? != b':' {
                    return None;
                }
                self.pos += 1;
                let val = self.parse_value()?;
                map.insert(key, val);
                self.skip_ws();
                match self.peek()? {
                    b',' => self.pos += 1,
                    b'}' => {
                        self.pos += 1;
                        return Some(Value::Object(map));
                    }
                    _ => return None,
                }
            }
        }
    }

    pub fn parse(input: &str) -> Option<Value> {
        let mut p = Parser {
            bytes: input.as_bytes(),
            pos: 0,
        };
        let val = p.parse_value()?;
        p.skip_ws();
        (p.pos == p.bytes.len()).then_some(val)
    }
}
