"use strict";

const { writeFile } = require("node:fs/promises");
const { setTimeout: delay } = require("node:timers/promises");
const native = require("./native");
const { Message } = require("./operation");
const { OperationState, StreamEventKind } = require("./events");
const {
  UnsupportedOperationError,
  OperationCancelledError,
  WebAIProviderError,
  ContentError,
  translateNativeError,
} = require("./errors");
const { collection, matcher, single, count } = require("./collections");

function safeParseJson(raw, fallback = null) {
  if (typeof raw !== "string" || !raw.trim()) return fallback;
  try {
    return JSON.parse(raw);
  } catch {
    return fallback;
  }
}

function wrapNative(fn) {
  try {
    return fn();
  } catch (err) {
    throw translateNativeError(err);
  }
}

function serializeEventsForNative(events) {
  return JSON.stringify(
    (events || []).map((ev) => ({
      kind: ev.kind,
      text: ev.text ?? "",
      metadata_json: ev.metadataJson ?? "",
    }))
  );
}

class Artifact {
  constructor(entry = {}, fallback = "") {
    this.id = String(entry.id || entry.file_id || "");
    this.name = String(entry.name || entry.file_name || entry.filename || fallback);
    this.kind = String(entry.kind || "file");
    this.mimeType = String(
      entry.mime_type || entry.mimeType || entry.media_type || entry.content_type || "application/octet-stream"
    );
    this.title = String(entry.title || "");
    for (const key of ["width", "height"]) {
      this[key] = Number.isSafeInteger(entry[key]) && entry[key] >= 0 ? entry[key] : null;
    }
    this.downloadUrl = entry.download_url || entry.downloadUrl || entry.resource_uri || entry.url || null;
    this.content =
      typeof entry.content === "string" || entry.content instanceof Uint8Array ? entry.content : null;
  }

  readBytes() {
    if (this.content == null) throw new ContentError("Artifact has no inline content");
    return Buffer.from(this.content);
  }

  readText(encoding = "utf8") {
    return typeof this.content === "string" ? this.content : this.readBytes().toString(encoding);
  }

  async save(path) {
    await writeFile(path, this.readBytes(), { flag: "wx" });
    return path;
  }
}

// Observe only. Approval and remote cancellation must be explicit caller actions.
async function waitResearch(
  research,
  session,
  { timeoutMs = 60_000, intervalMs = 1000, signal, cancelToken } = {}
) {
  for (const ms of [timeoutMs, intervalMs]) {
    if (!Number.isSafeInteger(ms) || ms < 0 || ms > 2147483647) {
      throw new RangeError("Invalid research timer");
    }
  }
  if (!intervalMs) throw new RangeError("intervalMs must be positive");
  const deadline = performance.now() + timeoutMs;
  const controller = new AbortController();
  const abort = () => controller.abort();
  const check = () => {
    if (signal?.aborted || cancelToken?.isCancelled()) {
      throw new OperationCancelledError("Research wait cancelled", { status: 7, code: "cancelled" });
    }
    if (controller.signal.aborted || performance.now() >= deadline) {
      throw new DOMException("Research deadline exceeded", "TimeoutError");
    }
  };
  if (!["planning", "running", 0, 2].includes(session.status)) return session;
  if (signal && (typeof signal.addEventListener !== "function" || typeof signal.removeEventListener !== "function")) {
    throw new TypeError("Expected an AbortSignal");
  }
  const timer = setTimeout(abort, timeoutMs);
  try {
    signal?.addEventListener("abort", abort, { once: true });
    let current = session;
    while (["planning", "running", 0, 2].includes(current.status)) {
      check();
      if (!current.sessionId) throw new WebAIProviderError("Research session ID required");
      let stop;
      const interrupted = new Promise((_, reject) => {
        stop = () => reject(new OperationCancelledError("Polling interrupted"));
        controller.signal.addEventListener("abort", stop, { once: true });
      });
      let next;
      try {
        next = await Promise.race([
          research.poll(current.sessionId, {
            chatId: current.chatId,
            signal: controller.signal,
            cancelToken,
          }),
          interrupted,
        ]);
      } finally {
        controller.signal.removeEventListener("abort", stop);
      }
      check();
      if (next.sessionId && next.sessionId !== current.sessionId) {
        throw new WebAIProviderError("Research session ID changed");
      }
      current = { ...next, sessionId: current.sessionId, chatId: next.chatId || current.chatId };
      if (!["planning", "running", 0, 2].includes(current.status)) break;
      const wake = Math.min(deadline, performance.now() + intervalMs);
      while (performance.now() < wake) {
        check();
        await delay(Math.min(cancelToken ? 50 : intervalMs, wake - performance.now()), undefined, {
          signal: controller.signal,
        });
      }
    }
    return current;
  } catch (error) {
    check();
    throw error;
  } finally {
    clearTimeout(timer);
    signal?.removeEventListener("abort", abort);
  }
}

// Keep assembly and on-demand part snapshots on the same replacement rules.
function recordPart(ev, k, output, reasoning, ordered) {
  const id = ev.partId ?? "";
  const kind = ev.kind;
  if (kind === k.ToolEvent) {
    ordered?.push({ type: "tool", id, event: ev });
    return;
  }
  const thinking =
    kind === k.ThinkingBegin ||
    kind === k.ThinkingDelta ||
    kind === k.ThinkingEnd ||
    kind === k.ThinkingReplace;
  if (
    !thinking &&
    kind !== k.OutputBegin &&
    kind !== k.OutputDelta &&
    kind !== k.OutputEnd &&
    kind !== k.OutputReplace
  ) {
    return;
  }
  const parts = thinking ? reasoning : output;
  let part = parts.get(id);
  if (!part) {
    part = { type: thinking ? "thinking" : "text", id, text: "" };
    parts.set(id, part);
    ordered?.push(part);
  }
  if (kind === k.ThinkingReplace || kind === k.OutputReplace) part.text = ev.text;
  else if (kind === k.ThinkingEnd || kind === k.OutputEnd) part.text ||= ev.text || "";
  else part.text += ev.text || "";
}

class Response {
  #chat = null;

  get chat() {
    return this.#chat;
  }

  get research() {
    let session = null;
    for (const ev of this.events) {
      if (ev.kind !== StreamEventKind.ResearchPlanReady && ev.kind !== StreamEventKind.ResearchProgress) continue;
      const raw = safeParseJson(ev.metadataJson, {});
      const id = raw?.session_id || raw?.sessionId || session?.sessionId;
      if (!id) continue;
      const previous = session?.sessionId === id ? session.raw : {};
      session = parseResearchSession({
        ...previous,
        ...raw,
        session_id: id,
        chat_id: raw?.chat_id || raw?.conversation_id || previous.chat_id || this.#chat?.id || "",
        status: raw?.status ?? ev.researchStatus,
      });
    }
    return session;
  }

  get fileReferences() {
    const raw = wrapNative(() => native.detailsExtractFileReferences(serializeEventsForNative(this.events)));
    return safeParseJson(raw, []).map((item) => ({
      url: item.url || "",
      name: item.name || "",
      messageId: item.message_id ?? null,
      mediaType: item.media_type ?? null,
      sizeBytes: item.size_bytes ?? null,
    }));
  }

  get artifactDetails() {
    const raw = wrapNative(() =>
      native.detailsExtractArtifacts(serializeEventsForNative(this.events), this.text || "", true)
    );
    return safeParseJson(raw, []).map((item) => new Artifact(item));
  }

  get sourceDetails() {
    const raw = wrapNative(() =>
      native.detailsExtractSources(serializeEventsForNative(this.events), this.text || "", true)
    );
    return safeParseJson(raw, [])
      .filter((item) => {
        if (!item.url) return Boolean(item.file_id);
        try {
          const parsed = new URL(item.url);
          return parsed.protocol === "http:" || parsed.protocol === "https:";
        } catch {
          return false;
        }
      })
      .map((item) => ({
        url: item.url || "",
        fileId: item.file_id ?? null,
        title: item.title || "",
        snippet: item.snippet || "",
        cited: item.cited ?? null,
      }));
  }

  get parts() {
    const ordered = [];
    const output = new Map();
    const reasoning = new Map();
    for (const ev of this.events) recordPart(ev, StreamEventKind, output, reasoning, ordered);
    return ordered.filter((part) => part.type === "tool" || part.text);
  }

  retry(options) {
    if (!this.#chat) throw new UnsupportedOperationError("A bound chat is required for retry");
    return this.#chat.responses.retry(this, options);
  }

  async branch() {
    const id = this.messageId || this.userMessageId;
    if (!this.#chat || !id) throw new UnsupportedOperationError("Branch requires chat and message IDs");
    return this.#chat.branch(id);
  }

  constructor({
    text = "",
    thinking = "",
    chatId = null,
    sources = [],
    artifacts = [],
    toolEvents = [],
    timing = null,
    events = [],
  } = {}) {
    this.text = text;
    this.thinking = thinking;
    this.chatId = chatId;
    this.sources = sources;
    this.artifacts = artifacts;
    this.toolEvents = toolEvents;
    this.timing = timing;
    this.events = events;
  }

  static fromEvents(events, timing, kinds = StreamEventKind, provider, boundId) {
    const output = new Map();
    const reasoning = new Map();
    const join = (parts) =>
      Array.from(parts.values(), (part) => part.text).filter(Boolean).join("\n");
    let chatId = null;
    let conversationId = boundId;
    let messageId;
    let userMessageId;
    const sources = [];
    const artifacts = [];
    const toolEvents = [];

    for (const ev of events) {
      const raw = ev.metadataJson;
      if (
        typeof raw === "string" &&
        raw &&
        (!chatId || !conversationId || raw.includes("message_id") || raw.includes("\\"))
      ) {
        const meta = safeParseJson(raw);
        if (meta && typeof meta === "object") {
          const remote = meta.conversation_id || meta.chat_id;
          if (!conversationId && typeof remote === "string" && remote) conversationId = remote;
          const cid = remote || meta.id;
          if (!chatId && typeof cid === "string" && cid) chatId = cid;
          if (typeof meta.message_id === "string" && meta.message_id) messageId = meta.message_id;
          if (typeof meta.user_message_id === "string" && meta.user_message_id) {
            userMessageId = meta.user_message_id;
          }
        }
      }
      recordPart(ev, kinds, output, reasoning);
      if (ev.kind === kinds.SourceDiscovered) {
        sources.push(safeParseJson(ev.metadataJson, ev.metadataJson || ev.text));
      } else if (ev.kind === kinds.ArtifactDiscovered) {
        artifacts.push(ev);
      } else if (ev.kind === kinds.ToolEvent) {
        toolEvents.push(ev);
      }
    }

    const response = new Response({
      text: join(output),
      thinking: join(reasoning),
      chatId,
      sources,
      artifacts,
      toolEvents,
      timing,
      events,
    });
    if (provider && conversationId) response.#chat = provider.chats.chat(conversationId);
    if (messageId) response.messageId = messageId;
    if (userMessageId) response.userMessageId = userMessageId;
    return response;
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

  search(query = "", { exact = false, startsWith = false, endsWith = false, single: reqSingle = false } = {}) {
    let mode = 0; // WP_MATCH_CONTAINS
    if (exact) mode = 1;
    else if (startsWith) mode = 2;
    else if (endsWith) mode = 3;
    const raw = wrapNative(() =>
      native.modelsSearch(JSON.stringify(this.models), String(query), mode, Boolean(reqSingle))
    );
    return safeParseJson(raw, []);
  }

  resolve(modelId = "", effortId = "", staticFallback = []) {
    const raw = wrapNative(() =>
      native.modelsResolveSelection(
        JSON.stringify(this.models),
        String(modelId || ""),
        String(effortId || ""),
        JSON.stringify(staticFallback || [])
      )
    );
    const parsed = safeParseJson(raw, {});
    return {
      modelId: parsed.model_id || "",
      modelTitle: parsed.model_title || "",
      effortId: parsed.effort_id || "",
      effortTitle: parsed.effort_title || "",
      fromCatalog: Boolean(parsed.from_catalog),
    };
  }
}

class ResponsesCollection {
  #drafts = new WeakMap();
  #completed = [];

  constructor(chat) {
    this.chat = chat;
  }

  create(text, options = {}) {
    const message = new Message(this.chat, text);
    const op = this.chat._provider.chats._operation(
      message,
      { ...options, chatId: this.chat.id },
      (response) => this.#completed.push(response)
    );
    this.#drafts.set(message, op);
    return op;
  }

  list({ predicate, limit = this.#completed.length } = {}) {
    count(limit);
    if (predicate == null) return this.#completed.slice(0, limit);
    if (typeof predicate !== "function") throw new TypeError("Expected a predicate");
    const matches = [];
    const length = this.#completed.length;
    for (let i = 0; i < length && matches.length < limit; i++) {
      const response = this.#completed[i];
      if (response && predicate(response)) matches.push(response);
    }
    return matches;
  }

  get(id) {
    return this.#completed.find((r) => id && (r.messageId === id || r.userMessageId === id)) ?? null;
  }

  first(predicate) {
    return this.list({ predicate, limit: 1 })[0] ?? null;
  }

  last(predicate) {
    if (predicate == null) return this.#completed.at(-1) ?? null;
    if (typeof predicate !== "function") throw new TypeError("Expected a predicate");
    return this.#completed.findLast((item) => predicate(item)) ?? null;
  }

  single(predicate) {
    return single(this.list({ predicate, limit: 2 }));
  }

  search(query, options = {}) {
    const match = matcher(query, options);
    const { predicate, limit } = options;
    if (predicate != null && typeof predicate !== "function") throw new TypeError("Expected a predicate");
    return this.list({
      limit,
      predicate: (r) =>
        (!predicate || predicate(r)) && (match(r.text) || match(r.messageId) || match(r.userMessageId)),
    });
  }

  find(query, options = {}) {
    if (options.single) return single(this.search(query, { ...options, limit: 2 }));
    if (options.last) return this.search(query, options).at(-1) ?? null;
    return this.search(query, { ...options, limit: 1 })[0] ?? null;
  }

  clear() {
    this.#completed.length = 0;
  }

  async history() {
    const chat = await this.chat._provider.chats.get(this.chat.id);
    return chat.messages;
  }

  delete(message) {
    const op = this.#drafts.get(message);
    if (!op) return false;
    if (op.state !== OperationState.Pending) throw new Error("Only unsent drafts can be removed");
    op.cancel();
    return this.#drafts.delete(message);
  }

  edit(target, text, options) {
    const id = typeof target === "string" ? target : target.userMessageId || target.id;
    if (!id) throw new TypeError("Editing requires a remote message ID");
    return this.create(text, { ...options, action: 1, targetMessageId: id });
  }

  retry(target, options) {
    const id =
      typeof target === "string"
        ? target
        : target.response?.messageId || target.messageId || target.userMessageId || target.id;
    if (!id) throw new TypeError("Retry requires a remote message ID");
    return this.create("", { ...options, action: 2, targetMessageId: id });
  }
}

class Chat {
  addHook(hook) {
    return require("./events").registerHook((this._hooks ??= new Set()), hook);
  }

  constructor(provider, { id, title = "", projectId = null, raw = null }) {
    this._provider = provider;
    this.id = id;
    this.title = title;
    this.projectId = projectId;
    this.raw = raw;
  }

  get messages() {
    return Message.fromHistory(this, this.raw);
  }

  async refresh() {
    const chat = await this._provider.chats.get(this.id);
    this.raw = chat.raw;
    this.projectId = chat.projectId;
    this.title = chat.title;
    return this;
  }

  get responses() {
    return (this._responses ??= new ResponsesCollection(this));
  }

  ask(text, options) {
    return this.responses.create(text, options);
  }

  message(id, text = "") {
    return new Message(this, text, id);
  }

  static fromJson(provider, rawJson, fallbackId = "") {
    const data = typeof rawJson === "string" ? safeParseJson(rawJson, {}) : rawJson || {};
    const id =
      data.id ||
      data.uuid ||
      data.conversationId ||
      data.conversation_id ||
      data.branched_from_conversation_id ||
      fallbackId;
    const title = data.title || data.name || "";
    const projectId =
      data.project_id ||
      data.project_uuid ||
      data.workspaceId ||
      data.gizmo_id ||
      data.conversation_template_id ||
      null;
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
    const id = data.gizmo?.id || data.id || data.uuid || data.workspaceId || "";
    const name = data.gizmo?.display?.name || data.gizmo?.name || data.name || data.title || "";
    const instructions =
      data.gizmo?.instructions ||
      data.instructions ||
      data.prompt_template ||
      data.customPersonality ||
      data.customInstructions ||
      "";
    return new Project(provider, {
      id: String(id),
      name: String(name),
      instructions: String(instructions),
      raw: data,
    });
  }

  get resources() {
    return parseAttachmentList(this.raw);
  }

  async refresh() {
    const project = await this._provider.projects.get(this.id);
    this.name = project.name;
    this.instructions = project.instructions;
    this.raw = project.raw;
    return this;
  }

  get chats() {
    return (this._chats ??= collection((options) => this.listChats(options)));
  }

  ask(text, options = {}) {
    return this._provider.chats.ask(text, { ...options, projectId: this.id });
  }

  rename(name) {
    return this.update({ name });
  }

  setInstructions(instructions) {
    return this.update({ instructions });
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
    id: String(data.id || data.uuid || data.file_id || data.assetId || data.path || data.fileName || ""),
    name: String(data.name || data.file_name || data.fileName || ""),
    mimeType: String(data.mime_type || data.mimeType || ""),
    raw: data,
  };
}

function parseAttachmentList(rawJson) {
  const parsed = typeof rawJson === "string" ? safeParseJson(rawJson, {}) : rawJson;
  const groups = [parsed?.docs, parsed?.files].filter((v) => Array.isArray(v) && v.length);
  if (!groups.length) groups.push(Array.isArray(parsed) ? parsed : parsed?.items);
  const seen = new Set();
  const result = [];
  for (const group of groups) {
    if (!Array.isArray(group)) continue;
    for (const raw of group) {
      if (!raw || typeof raw !== "object" || Array.isArray(raw)) continue;
      const entry = parseAttachment(raw);
      if (entry.id && seen.has(entry.id)) continue;
      if (entry.id) seen.add(entry.id);
      result.push(entry);
    }
  }
  return result;
}

function parseAudioLimits(rawJson) {
  const parsed = safeParseJson(rawJson, {});
  const numOrNull = (v) => (typeof v === "number" && Number.isFinite(v) ? v : null);
  return {
    provider: String(parsed?.provider || ""),
    defaultSampleRate: Number(parsed?.default_sample_rate || 16000),
    defaultChannels: Number(parsed?.default_channels || 1),
    supportedSampleRates: Array.isArray(parsed?.supported_sample_rates)
      ? parsed.supported_sample_rates.map(Number)
      : null,
    supportedChannels: Array.isArray(parsed?.supported_channels)
      ? parsed.supported_channels.map(Number)
      : null,
    supportedLanguages: Array.isArray(parsed?.supported_languages)
      ? parsed.supported_languages.map(String)
      : null,
    maxDurationSeconds: numOrNull(parsed?.max_duration_seconds),
    maxBytes: numOrNull(parsed?.max_bytes),
    maxBufferBytes: numOrNull(parsed?.max_buffer_bytes),
    maxUtteranceSeconds: numOrNull(parsed?.max_utterance_seconds),
    sessionTtlMs: numOrNull(parsed?.session_ttl_ms),
    silenceTimeoutSeconds: numOrNull(parsed?.silence_timeout_seconds),
    maxConcurrentSessions: numOrNull(parsed?.max_concurrent_sessions),
    supportsLanguageHint: Boolean(parsed?.supports_language_hint),
    supportsAutoLanguage: Boolean(parsed?.supports_auto_language),
    supportsLiveStream: Boolean(parsed?.supports_live_stream),
    supportsPartialTranscript: Boolean(parsed?.supports_partial_transcript),
    supportsFinalTranscript: Boolean(parsed?.supports_final_transcript),
    supportsConversationContext: Boolean(parsed?.supports_conversation_context),
    supportsAudioContextPrompt: Boolean(parsed?.supports_audio_context_prompt),
    requiresResampling: Boolean(parsed?.requires_resampling),
    supportedFormats: Array.isArray(parsed?.supported_formats)
      ? parsed.supported_formats.map(String)
      : [],
    file: parsed?.file || null,
    stream: parsed?.stream || null,
    limitKinds: parsed?.limit_kinds || {},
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
    chatId: String(parsed?.chat_id || parsed?.chatId || parsed?.conversation_id || ""),
    status: parsed?.status ?? null,
    plan: parsed?.plan ?? null,
    progress: parsed?.progress ?? null,
    report: parsed?.report ?? parsed?.text ?? parsed?.markdown ?? null,
    raw: parsed,
  };
}

module.exports = {
  safeParseJson,
  Artifact,
  waitResearch,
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
