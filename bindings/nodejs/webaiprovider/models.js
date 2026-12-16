"use strict";

function safeParseJson(raw, fallback = null) {
  if (typeof raw !== "string" || !raw.trim()) return fallback;
  try {
    return JSON.parse(raw);
  } catch {
    return fallback;
  }
}

class Response {
  constructor({ text = "", thinking = "", chatId = null, sources = [], artifacts = [], toolEvents = [], timing = null, events = [] } = {}) {
    this.text = text;
    this.thinking = thinking;
    this.chatId = chatId;
    this.sources = sources;
    this.artifacts = artifacts;
    this.toolEvents = toolEvents;
    this.timing = timing;
    this.events = events;
  }

  static fromEvents(events, timing, StreamEventKind) {
    let text = "";
    let thinking = "";
    let chatId = null;
    const sources = [];
    const artifacts = [];
    const toolEvents = [];

    for (const ev of events) {
      if (!chatId && ev.metadataJson) {
        const meta = safeParseJson(ev.metadataJson);
        if (meta && typeof meta === "object") {
          const cid = meta.conversation_id || meta.chat_id || meta.id;
          if (typeof cid === "string" && cid) chatId = cid;
        }
      }
      if (ev.kind === StreamEventKind.ThinkingDelta) {
        thinking += ev.text;
      } else if (ev.kind === StreamEventKind.ThinkingReplace) {
        thinking = ev.text;
      } else if (ev.kind === StreamEventKind.OutputDelta) {
        text += ev.text;
      } else if (ev.kind === StreamEventKind.OutputReplace) {
        text = ev.text;
      } else if (ev.kind === StreamEventKind.SourceDiscovered) {
        sources.push(safeParseJson(ev.metadataJson, ev.metadataJson || ev.text));
      } else if (ev.kind === StreamEventKind.ArtifactDiscovered) {
        artifacts.push(ev);
      } else if (ev.kind === StreamEventKind.ToolEvent) {
        toolEvents.push(ev);
      }
    }

    return new Response({ text, thinking, chatId, sources, artifacts, toolEvents, timing, events });
  }
}

class ModelCatalog {
  constructor(models, defaultModel, raw) {
    this.models = models;
    this.defaultModel = defaultModel;
    this.raw = raw;
  }

  static fromJson(rawJson) {
    const parsed = safeParseJson(rawJson, {});
    const list = Array.isArray(parsed)
      ? parsed
      : Array.isArray(parsed?.models)
        ? parsed.models
        : [];
    const models = [];
    for (const item of list) {
      if (!item || typeof item !== "object") continue;
      const id = item.slug || item.id || item.name || "";
      if (!id) continue;
      models.push({
        id: String(id),
        title: String(item.title || item.name || id),
        raw: item,
      });
    }
    const defaultModel =
      parsed?.default_model || parsed?.default || (models[0] ? models[0].id : null);
    return new ModelCatalog(models, defaultModel, parsed);
  }

  find(query = "") {
    const q = String(query || "").trim().toLowerCase();
    if (!q) {
      return this.models.find((m) => m.id === this.defaultModel) || this.models[0] || null;
    }
    return (
      this.models.find((m) => m.id.toLowerCase() === q || m.title.toLowerCase() === q) ||
      this.models.find(
        (m) => m.id.toLowerCase().includes(q) || m.title.toLowerCase().includes(q)
      ) ||
      null
    );
  }
}

class Chat {
  constructor(provider, { id, title = "", projectId = null, raw = null }) {
    this._provider = provider;
    this.id = id;
    this.title = title;
    this.projectId = projectId;
    this.raw = raw;
  }

  static fromJson(provider, rawJson) {
    const data = typeof rawJson === "string" ? safeParseJson(rawJson, {}) : rawJson || {};
    const id = data.id || data.uuid || data.conversationId || data.conversation_id || "";
    const title = data.title || data.name || "";
    const projectId = data.project_id || data.project_uuid || data.workspaceId || null;
    return new Chat(provider, { id: String(id), title: String(title), projectId, raw: data });
  }

  send(prompt, options = {}) {
    return this._provider.chats.send(prompt, { ...options, chatId: this.id });
  }

  stream(prompt, options = {}) {
    return this._provider.chats.stream(prompt, { ...options, chatId: this.id });
  }

  edit(messageId, newPrompt, options = {}) {
    return this._provider.chats.edit(this.id, messageId, newPrompt, options);
  }

  retry(messageId, options = {}) {
    return this._provider.chats.retry(this.id, messageId, options);
  }

  async rename(title) {
    await this._provider.chats.rename(this.id, title);
    this.title = title;
  }

  delete() {
    return this._provider.chats.delete(this.id);
  }

  branch(messageId) {
    return this._provider.chats.branch(this.id, messageId);
  }

  async moveToProject(projectId = null) {
    await this._provider.chats.moveToProject(this.id, projectId);
    this.projectId = projectId;
  }

  download(resourceUri) {
    return this._provider.chats.download(this.id, resourceUri);
  }
}

class Project {
  constructor(provider, { id, name = "", instructions = "", raw = null }) {
    this._provider = provider;
    this.id = id;
    this.name = name;
    this.instructions = instructions;
    this.raw = raw;

    this.attachments = {
      list: () => this._provider.projects.listAttachments(this.id),
      upload: (filename, data, mimeType = "application/octet-stream") =>
        this._provider.projects.uploadAttachment(this.id, filename, data, mimeType),
      delete: (attachmentId) => this._provider.projects.deleteAttachment(this.id, attachmentId),
    };
  }

  static fromJson(provider, rawJson) {
    const data = typeof rawJson === "string" ? safeParseJson(rawJson, {}) : rawJson || {};
    const id = data.id || data.uuid || data.workspaceId || "";
    const name = data.name || data.title || "";
    const instructions = data.instructions || data.prompt_template || data.customInstructions || "";
    return new Project(provider, {
      id: String(id),
      name: String(name),
      instructions: String(instructions),
      raw: data,
    });
  }

  listChats(options = {}) {
    return this._provider.projects.listChats(this.id, options);
  }

  async update({ name = "", instructions = "" } = {}) {
    const updated = await this._provider.projects.update(this.id, { name, instructions });
    if (updated.name) this.name = updated.name;
    if (updated.instructions) this.instructions = updated.instructions;
    this.raw = updated.raw;
    return this;
  }

  delete() {
    return this._provider.projects.delete(this.id);
  }
}

function parseAttachment(raw) {
  const data = typeof raw === "string" ? safeParseJson(raw, {}) : raw || {};
  return {
    id: String(data.id || data.uuid || data.file_id || ""),
    name: String(data.name || data.file_name || data.fileName || ""),
    mimeType: String(data.mime_type || data.mimeType || ""),
    raw: data,
  };
}

function parseAttachmentList(rawJson) {
  const parsed = safeParseJson(rawJson, {});
  const list = Array.isArray(parsed)
    ? parsed
    : Array.isArray(parsed?.files)
      ? parsed.files
      : Array.isArray(parsed?.docs)
        ? parsed.docs
        : Array.isArray(parsed?.items)
          ? parsed.items
          : [];
  return list.map(parseAttachment);
}

function parseAudioLimits(rawJson) {
  const parsed = safeParseJson(rawJson, {});
  return {
    provider: String(parsed?.provider || ""),
    defaultSampleRate: Number(parsed?.default_sample_rate || 16000),
    defaultChannels: Number(parsed?.default_channels || 1),
    supportsLiveStream: Boolean(parsed?.supports_live_stream),
    supportedFormats: Array.isArray(parsed?.supported_formats)
      ? parsed.supported_formats.map(String)
      : [],
    raw: parsed,
  };
}

function parseTranscriptionResult(rawJson) {
  const parsed = typeof rawJson === "string" ? safeParseJson(rawJson, {}) : rawJson || {};
  return {
    text: String(parsed?.text || ""),
    language: String(parsed?.language || ""),
    durationMs: Number(parsed?.duration_ms ?? parsed?.durationMs ?? 0),
    raw: parsed,
  };
}

function parseResearchSession(rawJson) {
  const parsed = typeof rawJson === "string" ? safeParseJson(rawJson, {}) : rawJson || {};
  return {
    sessionId: String(parsed?.session_id || parsed?.sessionId || parsed?.id || ""),
    chatId: String(parsed?.chat_id || parsed?.chatId || ""),
    status: parsed?.status ?? null,
    plan: parsed?.plan ?? null,
    progress: parsed?.progress ?? null,
    report: parsed?.report ?? parsed?.text ?? null,
    raw: parsed,
  };
}

module.exports = {
  safeParseJson,
  Response,
  ModelCatalog,
  Chat,
  Project,
  parseAttachment,
  parseAttachmentList,
  parseAudioLimits,
  parseTranscriptionResult,
  parseResearchSession,
};
