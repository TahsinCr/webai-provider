//! Typed history and bounded traversal for chat and project resources.
use crate::models::json::{self, Value};
use crate::operation::local_error;
use crate::{
    sys, AsyncChatHandle, AsyncChatSendBuilder, AsyncClient, AsyncMessageOperation, AttachmentInfo,
    ChatHandle, ChatSendBuilder, ChatSummary, Client, MessageOperation, ProjectInfo, Response,
    Result,
};
use std::collections::HashSet;

/// One remote history entry. The original chat JSON remains available through get().
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Message {
    pub id: String,
    pub role: String,
    pub text: String,
    pub channel: Option<String>,
    pub attachments: Vec<AttachmentInfo>,
}

impl Message {
    pub fn edit<'a>(
        &self,
        chat: &ChatHandle<'a>,
        text: impl Into<String>,
    ) -> Result<MessageOperation<'a>> {
        chat.edit(&self.id, text).operation()
    }
    pub fn retry<'a>(&self, chat: &ChatHandle<'a>) -> Result<MessageOperation<'a>> {
        chat.retry(&self.id).operation()
    }
    pub fn edit_async(
        &self,
        chat: &AsyncChatHandle,
        text: impl Into<String>,
    ) -> Result<AsyncMessageOperation> {
        chat.edit(&self.id, text).operation()
    }
    pub fn retry_async(&self, chat: &AsyncChatHandle) -> Result<AsyncMessageOperation> {
        chat.retry(&self.id).operation()
    }

    fn parse(entry: &Value, node: Option<&Value>) -> Option<Self> {
        let id = ["uuid", "responseId", "id"]
            .iter()
            .find_map(|key| match entry.get(key)? {
                Value::Number(n) if n.is_finite() && *n != 0.0 => Some(n.to_string()),
                value => value.as_str().filter(|s| !s.is_empty()).map(String::from),
            })
            .or_else(|| node?.get_str("id").map(String::from))?;
        if id.is_empty() {
            return None;
        }
        let sender = entry
            .get("author")
            .and_then(|v| v.get_str("role"))
            .or_else(|| entry.get_str("sender"))
            .or_else(|| entry.get_str("role"))
            .unwrap_or_default()
            .to_ascii_lowercase();
        if node.is_some() && !matches!(sender.as_str(), "user" | "assistant") {
            return None;
        }
        let role = if matches!(sender.as_str(), "user" | "human") {
            "user"
        } else {
            "assistant"
        };
        let content = entry.get("content");
        let parts = content
            .map(|v| v.get("parts").unwrap_or(v))
            .and_then(Value::as_array);
        let mut text = parts
            .unwrap_or_default()
            .iter()
            .filter_map(|v| v.as_str().or_else(|| v.get_str("text")))
            .collect::<Vec<_>>()
            .join("\n");
        if text.is_empty() {
            text = entry
                .get_str("text")
                .or_else(|| entry.get_str("message"))
                .or_else(|| entry.get_str("content"))
                .unwrap_or_default()
                .into();
        }
        Some(Self {
            id,
            role: role.into(),
            text,
            channel: content.and_then(|v| v.get_str("channel")).map(String::from),
            attachments: ["attachments", "files"]
                .iter()
                .find_map(|key| entry.get(key)?.as_array().filter(|a| !a.is_empty()))
                .unwrap_or_default()
                .iter()
                .filter(|v| v.as_object().is_some())
                .map(|v| {
                    let mut info = AttachmentInfo::from_json(v.to_json_string());
                    if let Some(name) = v.get_str("file_name") {
                        info.name = name.into();
                    }
                    if info.name.is_empty() {
                        info.name = "file".into();
                    }
                    if let Some(mime) = v.get_str("file_type") {
                        info.mime_type = mime.into();
                    }
                    info
                })
                .collect(),
        })
    }
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Responses {
    pub messages: Vec<Message>,
}

pub(crate) fn history_id(raw: &str) -> Option<String> {
    let data = json::parse(raw)?;
    [
        "conversation_id",
        "uuid",
        "id",
        "conversationId",
        "branched_from_conversation_id",
    ]
    .iter()
    .find_map(|key| data.get_str(key).filter(|s| !s.is_empty()))
    .map(String::from)
}

fn at<'a>(mut value: &'a Value, path: &[usize]) -> Option<&'a Value> {
    for index in path {
        value = value.as_array()?.get(*index)?;
    }
    Some(value)
}

fn turn_history(turns: &[Value]) -> Vec<Message> {
    let mut messages = Vec::new();
    for (i, turn) in turns.iter().rev().enumerate() {
        if turn.as_array().is_none() {
            continue;
        }
        let id = at(turn, &[0, 1])
            .and_then(Value::as_str)
            .map(String::from)
            .unwrap_or_else(|| format!("turn-{i}"));
        let user = at(turn, &[2, 0, 0])
            .and_then(Value::as_str)
            .filter(|s| !s.is_empty());
        let candidate = at(turn, &[3, 0, 0]);
        let field = |path: &[usize]| at(candidate?, path)?.as_str();
        let mut answer = field(&[1, 0]);
        if answer.is_some_and(|s| {
            s.starts_with("https://googleusercontent.com/card_content/")
                || s.starts_with("http://googleusercontent.com/card_content/")
        }) {
            answer = field(&[22, 0]).or(answer);
        }
        let thoughts = field(&[37, 0, 0]).map(str::trim).filter(|s| !s.is_empty());
        let mut add = |suffix: &str, role: &str, text: &str, channel: Option<&str>| {
            messages.push(Message {
                id: format!("{id}{suffix}"),
                role: role.into(),
                text: text.into(),
                channel: channel.map(String::from),
                attachments: Vec::new(),
            })
        };
        if let Some(text) = user {
            add(":user", "user", text, None);
        }
        if let Some(text) = thoughts {
            add(":model:thoughts", "assistant", text, Some("analysis"));
        }
        if let Some(text) = answer {
            add(":model", "assistant", text, Some("final"));
        } else if user.is_none() && thoughts.is_none() {
            add("", "assistant", "", Some("final"));
        }
    }
    messages
}

/// Mutually exclusive, case-insensitive query modes for local SDK records.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum MatchMode {
    #[default]
    Contains,
    Exact,
    StartsWith,
    EndsWith,
}

impl MatchMode {
    pub fn matches(self, query: &str) -> impl Fn(&str) -> bool {
        let needle = query.to_lowercase();
        move |value| {
            let text = value.to_lowercase();
            match self {
                Self::Contains => text.contains(&needle),
                Self::Exact => text == needle,
                Self::StartsWith => text.starts_with(&needle),
                Self::EndsWith => text.ends_with(&needle),
            }
        }
    }
}

impl Responses {
    /// Search the assistant history in its original order, without fetching a page.
    pub fn search(
        &self,
        query: &str,
        mode: MatchMode,
    ) -> impl DoubleEndedIterator<Item = &Message> {
        let matches = mode.matches(query);
        self.list()
            .filter(move |m| matches(&m.id) || matches(&m.text))
    }

    pub fn single(&self, mut predicate: impl FnMut(&Message) -> bool) -> Result<Option<&Message>> {
        let mut matches = self.list().filter(|m| predicate(m));
        let first = matches.next();
        if matches.next().is_some() {
            return Err(local_error(
                sys::WP_ERR_AMBIGUOUS_MATCH,
                "ambiguous_match",
                "Multiple responses matched",
            ));
        }
        Ok(first)
    }

    pub fn from_json(raw: &str) -> Result<Self> {
        let value = json::parse(raw)
            .filter(|v| v.as_object().is_some() || v.as_array().is_some())
            .ok_or_else(|| {
                local_error(
                    sys::WP_ERR_FRAME_DECODE,
                    "frame_decode",
                    "Invalid chat history",
                )
            })?;
        let messages = if value.as_array().is_some() {
            turn_history(
                at(&value, &[0])
                    .and_then(Value::as_array)
                    .unwrap_or_default(),
            )
        } else if let Some(map) = value.get("mapping").and_then(Value::as_object) {
            let mut seen = HashSet::new();
            let mut chain = Vec::new();
            let mut next = value.get_str("current_node");
            while let Some(id) = next {
                if !seen.insert(id) {
                    break;
                }
                let Some(node) = map.get(id) else {
                    break;
                };
                chain.push(node);
                next = node.get_str("parent");
            }
            if chain.is_empty() {
                chain.extend(map.values());
            } else {
                chain.reverse();
            }
            chain
                .into_iter()
                .filter_map(|node| Message::parse(node.get("message")?, Some(node)))
                .collect()
        } else {
            ["chat_messages", "messages", "responses"]
                .iter()
                .find_map(|key| value.get(key)?.as_array().filter(|a| !a.is_empty()))
                .unwrap_or_default()
                .iter()
                .filter_map(|v| Message::parse(v, None))
                .collect()
        };
        Ok(Self { messages })
    }
    pub fn get(&self, id: &str) -> Option<&Message> {
        self.messages.iter().find(|m| m.id == id)
    }
    pub fn list(&self) -> impl DoubleEndedIterator<Item = &Message> {
        self.messages.iter().filter(|m| m.role == "assistant")
    }
}

impl Response {
    fn metadata_id(&self, field: &str) -> Option<String> {
        self.events.iter().rev().find_map(|ev| {
            json::parse(&ev.metadata_json)?
                .get_str(field)
                .filter(|id| !id.is_empty())
                .map(String::from)
        })
    }
    fn action_id(&self) -> Result<String> {
        self.message_id()
            .or_else(|| self.user_message_id())
            .ok_or_else(|| {
                local_error(
                    sys::WP_ERR_INVALID_ARG,
                    "invalid_arg",
                    "Response has no remote message ID",
                )
            })
    }
    pub fn retry<'a>(&self, chat: &ChatHandle<'a>) -> Result<MessageOperation<'a>> {
        chat.retry(self.action_id()?).operation()
    }
    pub fn retry_async(&self, chat: &AsyncChatHandle) -> Result<AsyncMessageOperation> {
        chat.retry(self.action_id()?).operation()
    }
    pub fn branch(&self, chat: &ChatHandle<'_>) -> Result<String> {
        chat.branch(&self.action_id()?)
    }
    pub async fn branch_async(&self, chat: &AsyncChatHandle) -> Result<String> {
        chat.branch(&self.action_id()?).await
    }
    pub fn message_id(&self) -> Option<String> {
        self.metadata_id("message_id")
    }
    pub fn user_message_id(&self) -> Option<String> {
        self.metadata_id("user_message_id")
    }
}

impl ChatHandle<'_> {
    pub fn responses(&self) -> Result<Responses> {
        Responses::from_json(&self.get()?)
    }
}
impl AsyncChatHandle {
    pub async fn responses(&self) -> Result<Responses> {
        Responses::from_json(&self.get().await?)
    }
}

/// Keep paginated calls bounded, including providers returning more rows than requested.
pub(crate) struct Pager<T> {
    limit: usize,
    seen: HashSet<String>,
    pub(crate) items: Vec<T>,
    cursor: Option<String>,
}

impl<T> Pager<T> {
    pub(crate) fn new(limit: usize) -> Self {
        Self {
            limit,
            seen: HashSet::new(),
            items: Vec::new(),
            cursor: None,
        }
    }
    pub(crate) fn request(&self) -> Option<(Option<&str>, u32)> {
        let size = (self.limit - self.items.len()).min(50) as u32;
        (size > 0).then_some((self.cursor.as_deref(), size))
    }
    pub(crate) fn push(&mut self, items: Vec<T>, next: Option<String>) -> Result<bool> {
        self.items
            .extend(items.into_iter().take(self.limit - self.items.len()));
        if self.items.len() == self.limit {
            return Ok(false);
        }
        let Some(next) = next.filter(|s| !s.is_empty()) else {
            return Ok(false);
        };
        if self.seen.len() >= 499 {
            return Err(local_error(
                sys::WP_ERR_PROVIDER,
                "page_limit",
                "Exceeded 500 pages",
            ));
        }
        if !self.seen.insert(next.clone()) {
            return Err(local_error(
                sys::WP_ERR_PROVIDER,
                "invalid_cursor",
                "Repeated page cursor",
            ));
        }
        self.cursor = Some(next);
        Ok(true)
    }
}

pub struct ProjectHandle<'a> {
    pub(crate) client: &'a Client,
    pub(crate) id: String,
}

impl<'a> ProjectHandle<'a> {
    pub fn id(&self) -> &str {
        &self.id
    }
    pub fn get(&self) -> Result<ProjectInfo> {
        self.client.projects().get(&self.id)
    }
    pub fn rename(&self, name: &str) -> Result<ProjectInfo> {
        self.client.projects().update(&self.id, Some(name), None)
    }
    pub fn set_instructions(&self, text: &str) -> Result<ProjectInfo> {
        self.client.projects().update(&self.id, None, Some(text))
    }
    pub fn delete(&self) -> Result<()> {
        self.client.projects().delete(&self.id)
    }
    pub fn send(&self, text: impl Into<String>) -> ChatSendBuilder<'a> {
        self.client.chats().send(text).project_id(&self.id)
    }
    pub fn ask(&self, text: impl Into<String>) -> Result<MessageOperation<'a>> {
        self.send(text).operation()
    }
    pub fn attachments(&self) -> Result<Vec<AttachmentInfo>> {
        self.client.projects().list_attachments(&self.id)
    }
    pub fn upload(&self, filename: &str, mime: &str, data: &[u8]) -> Result<AttachmentInfo> {
        self.client
            .projects()
            .upload_attachment(&self.id, filename, mime, data)
    }
    pub fn delete_attachment(&self, id: &str) -> Result<()> {
        self.client.projects().delete_attachment(&self.id, id)
    }
    pub fn chats(&self, limit: usize) -> Result<Vec<ChatSummary>> {
        let mut pager = Pager::new(limit);
        while let Some((cursor, size)) = pager.request() {
            let page = self.client.projects().list_chats(&self.id, size, cursor)?;
            if !pager.push(page.items, page.next_cursor)? {
                break;
            }
        }
        Ok(pager.items)
    }
}

#[derive(Clone)]
pub struct AsyncProjectHandle {
    pub(crate) client: AsyncClient,
    pub(crate) id: String,
}

impl AsyncProjectHandle {
    pub fn id(&self) -> &str {
        &self.id
    }
    pub async fn get(&self) -> Result<ProjectInfo> {
        self.client.projects().get(&self.id).await
    }
    pub async fn rename(&self, name: &str) -> Result<ProjectInfo> {
        self.client
            .projects()
            .update(&self.id, Some(name), None)
            .await
    }
    pub async fn set_instructions(&self, text: &str) -> Result<ProjectInfo> {
        self.client
            .projects()
            .update(&self.id, None, Some(text))
            .await
    }
    pub async fn delete(&self) -> Result<()> {
        self.client.projects().delete(&self.id).await
    }
    pub fn send(&self, text: impl Into<String>) -> AsyncChatSendBuilder {
        self.client.chats().send(text).project_id(&self.id)
    }
    pub fn ask(&self, text: impl Into<String>) -> Result<AsyncMessageOperation> {
        self.send(text).operation()
    }
    pub async fn attachments(&self) -> Result<Vec<AttachmentInfo>> {
        self.client.projects().list_attachments(&self.id).await
    }
    pub async fn upload(
        &self,
        filename: &str,
        mime: &str,
        data: Vec<u8>,
    ) -> Result<AttachmentInfo> {
        self.client
            .projects()
            .upload_attachment(&self.id, filename, mime, data)
            .await
    }
    pub async fn delete_attachment(&self, id: &str) -> Result<()> {
        self.client.projects().delete_attachment(&self.id, id).await
    }
    pub async fn chats(&self, limit: usize) -> Result<Vec<ChatSummary>> {
        let mut pager = Pager::new(limit);
        while let Some((cursor, size)) = pager.request() {
            let page = self
                .client
                .projects()
                .list_chats(&self.id, size, cursor)
                .await?;
            if !pager.push(page.items, page.next_cursor)? {
                break;
            }
        }
        Ok(pager.items)
    }
}

pub(crate) fn aggregate_chats(
    limit: usize,
    projects: Vec<ProjectInfo>,
    mut fetch: impl FnMut(Option<&str>, Option<&str>, u32) -> Result<crate::ChatPage>,
) -> Result<Vec<ChatSummary>> {
    let mut positions = std::collections::HashMap::<String, usize>::new();
    let mut merged = Vec::<ChatSummary>::new();
    let mut project_ids = HashSet::new();
    for scope in std::iter::once(None).chain(projects.iter().map(|p| Some(p.id.as_str()))) {
        if let Some(id) = scope {
            if id.is_empty() || !project_ids.insert(id) {
                continue;
            }
        }
        let mut pager = Pager::new(limit);
        let mut ids = HashSet::new();
        while let Some((cursor, size)) = pager.request() {
            let page = fetch(scope, cursor, size)?;
            let rows = page
                .items
                .into_iter()
                .filter(|c| !c.id.is_empty() && ids.insert(c.id.clone()))
                .collect();
            if !pager.push(rows, page.next_cursor)? {
                break;
            }
        }
        for mut chat in pager.items {
            if chat.project_id.is_none() {
                chat.project_id = scope.map(str::to_owned);
            }
            if let Some(&index) = positions.get(&chat.id) {
                if merged[index].project_id.is_none() && chat.project_id.is_some() {
                    merged[index] = chat;
                }
            } else if merged.len() < limit {
                positions.insert(chat.id.clone(), merged.len());
                merged.push(chat);
            }
        }
    }
    Ok(merged)
}
