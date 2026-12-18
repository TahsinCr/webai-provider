"use strict";

const { markdownLinks, sandboxName } = require("./markdown");
const { writeFile } = require("node:fs/promises");
const { setTimeout: delay } = require("node:timers/promises");
const { OperationCancelledError, WebAIProviderError, ContentError } = require("./errors");
const { StreamEventKind: Kind } = require("./events");

class Artifact {
  constructor(entry, fallback = "") {
    this.id = String(entry.id || entry.file_id || "");
    this.name = String(entry.name || entry.file_name || entry.filename || fallback);
    this.kind = String(entry.kind || "file");
    this.mimeType = String(entry.mime_type || entry.mimeType || entry.media_type || entry.content_type || "application/octet-stream");
    this.title = String(entry.title || "");
    for (const key of ["width", "height"]) {
      this[key] = Number.isSafeInteger(entry[key]) && entry[key] >= 0 ? entry[key] : null;
    }
    this.downloadUrl = entry.download_url || entry.downloadUrl || entry.resource_uri || entry.url || null;
    this.content = typeof entry.content === "string" || entry.content instanceof Uint8Array
      ? entry.content : null;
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

function validWebLink(value) {
  if (typeof value !== "string" || value.length > 8192 || !/^https?:\/\/[^/]/i.test(value) ||
      /[\x00-\x20\x7f\\]/.test(value)) return false;
  try {
    const url = new URL(value);
    return !!url.hostname && !url.username && !url.password;
  } catch { return false; }
}

const sourceKeys = ["citations", "sources", "content_references", "annotations", "items",
  "grouped_webpages", "webSearchResults", "web_search_results", "entries"];
const nestedKeys = ["metadata", "native", "content", "candidate", "grounding_metadata",
  "groundingMetadata"];

function clean(value, limit) {
  const text = String(value || "").replace(/[\x00-\x1f\x7f]/g, "").replace(/\s+/gu, " ").trim();
  if (text.length <= limit) return text;
  return Array.from(text.slice(0, limit * 2)).slice(0, limit).join("");
}

// HTTP(S) metadata only. Do not follow links or derive a local save path.
const fileGroups = ["files", "resources", "attachments", "artifacts", "resource", "file",
  "output_files", "files_metadata"];
const containers = ["metadata", "native", "native_message", "content", "parts", "value"];
function fileReferences(events) {
  const found = new Map();
  let budget = 2048;
  function visit(value, resource, owner, depth) {
    if (depth > 7 || budget-- <= 0 || found.size >= 128 || !value || typeof value !== "object") return;
    if (Array.isArray(value)) {
      for (const item of value.slice(0, 128)) visit(item, resource, owner, depth + 1);
      return;
    }
    if (value.role || value.author) owner = value.id || owner;
    if (resource || value.download_url || value.file_path || value.asset_pointer) {
      const native = value.metadata?.native;
      const merged = native && typeof native === "object" && !Array.isArray(native)
        ? { ...native, ...value } : value;
      const url = ["download_url", "remote_url", "file_path", "path", "url", "asset_pointer"]
        .map(k => merged[k]).find(v => typeof v === "string" && v);
      if (validWebLink(url) && !found.has(url)) {
        const parsed = new URL(url);
        let path = parsed.pathname;
        try { path = decodeURIComponent(path); } catch {}
        const name = merged.name || merged.file_name || merged.filename || path.split("/").at(-1) || parsed.host;
        const messageId = merged.message_id || owner;
        const media = merged.media_type || merged.mime_type || merged.content_type;
        const size = Object.hasOwn(merged, "size_bytes") ? merged.size_bytes : merged.size;
        found.set(url, {
          url, name: clean(name, 200),
          messageId: typeof messageId === "string" && messageId && messageId.length <= 512 && [...messageId].length <= 256 ? messageId : null,
          mediaType: typeof media === "string" && /^[\w!#$&^.+-]+\/[\w!#$&^.+-]+$/.test(media) ? media.slice(0,120) : null,
          sizeBytes: Number.isSafeInteger(size) && size >= 0 ? size : null,
        });
      }
    }
    if (value.text) visit(value.text, false, owner, depth + 1);
    for (const k of fileGroups) if (value[k]) visit(value[k], true, owner, depth + 1);
    for (const k of containers) if (value[k]) visit(value[k], false, owner, depth + 1);
  }
  for (const event of events) {
    if (budget <= 0 || found.size === 128) break;
    if (!event.metadataJson) continue;
    let root;
    try { root = JSON.parse(event.metadataJson); } catch { continue; }
    visit(root, event.kind === Kind.ArtifactDiscovered, root?.message_id, 0);
  }
  return [...found.values()];
}

function details(events, artifacts, text = "") {
  const items = [];
  const seen = new Set();
  const kind = artifacts ? Kind.ArtifactDiscovered : Kind.SourceDiscovered;
  function add(entry, fallback = "") {
    if (typeof entry === "string") entry = { url: entry };
    if (!entry || typeof entry !== "object" || Array.isArray(entry) || items.length >= 128) return;
    if (artifacts) {
      const item = new Artifact(entry, fallback);
      if (item.downloadUrl && item.content == null) {
        if (seen.has(item.downloadUrl)) return;
        seen.add(item.downloadUrl);
      }
      items.push(item);
      return;
    }
    const v = entry.web || entry.source || entry.url_citation || entry;
    if (typeof v !== "object") return;
    const url = v.url || v.uri || v.href || (v.file_id ? "" : fallback);
    const fileId = !url && typeof v.file_id === "string" ? v.file_id : null;
    if (fileId ? fileId.length > 512 || [...fileId].length > 256 || /[\x00-\x1f\x7f]/.test(fileId) : !validWebLink(url)) return;
    const key = fileId ? "file:" + fileId : url;
    if (seen.has(key)) return;
    seen.add(key);
    items.push({ url, fileId, title: clean(fileId ? v.title || v.filename || v.name || fileId : v.title || v.name || entry.title || url, 200),
      snippet: fileId ? "" : clean(v.description || v.snippet || entry.description || entry.snippet, 1200),
      cited: typeof v.cited === "boolean" ? v.cited : null });
  }
  let budget = 2048;
  function visit(value, direct, fallback, depth = 0) {
    if (depth > 4 || budget-- <= 0 || items.length >= 128) return;
    if (Array.isArray(value)) {
      for (const entry of value.slice(0, 128)) visit(entry, direct, fallback, depth + 1);
      return;
    }
    if (direct) add(value ?? (fallback ? {} : null), fallback);
    if (!value || typeof value !== "object") return;
    for (const key of artifacts ? ["files", "artifacts"] : sourceKeys) {
      const child = value[key];
      if (Array.isArray(child)) {
        for (const item of child.slice(0, 128)) visit(item, true, "", depth + 1);
      } else if (child) visit(child, true, "", depth + 1);
    }
    if (value.search_result_groups) visit(value.search_result_groups, false, "", depth + 1);
    for (const key of nestedKeys) if (value[key]) visit(value[key], false, "", depth + 1);
    if (!artifacts) for (const key of ["grounding_chunks", "groundingChunks"]) {
      if (!Array.isArray(value[key])) continue;
      for (const item of value[key].slice(0, 128)) {
        if (budget-- <= 0 || items.length >= 128) return;
        add(item);
      }
    }
  }
  for (const ev of events) {
    if (ev.kind !== kind && ev.kind !== Kind.ResponsePartsResolved) continue;
    let raw;
    try { raw = JSON.parse(ev.metadataJson); } catch { raw = null; }
    visit(raw, ev.kind === kind, ev.kind === kind ? ev.text : "");
    if (items.length >= 128 || budget <= 0) break;
  }
  // Structured metadata wins over links, even when it arrived after the text.
  if (items.length < 128) for (const [label, url] of markdownLinks(text)) {
    if (artifacts) {
      const name = sandboxName(url);
      if (name) add({ url, name: clean(label || name, 200) });
    } else add({ url, title: label });
    if (items.length >= 128) break;
  }
  return items;
}

// Observe only. Approval and remote cancellation must be explicit caller actions.
async function waitResearch(research, session, {
  timeoutMs = 60_000, intervalMs = 1000, signal, cancelToken,
} = {}) {
  for (const ms of [timeoutMs, intervalMs]) {
    if (!Number.isSafeInteger(ms) || ms < 0 || ms > 2147483647) throw new RangeError("Invalid research timer");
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
        next = await Promise.race([research.poll(current.sessionId, {
          chatId: current.chatId, signal: controller.signal, cancelToken,
        }), interrupted]);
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
        await delay(Math.min(cancelToken ? 50 : intervalMs, wake - performance.now()), undefined,
          { signal: controller.signal });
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

module.exports = { Artifact, details, fileReferences, waitResearch };
