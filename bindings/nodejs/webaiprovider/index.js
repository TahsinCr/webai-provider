"use strict";

const path = require("node:path");
const { existsSync } = require("node:fs");
const { EventEmitter } = require("node:events");
const native = require("./native");
const {
  ProfileDependencyError,
  ProfileSessionNotFoundError,
  translateNativeError,
} = require("./errors");
const {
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
} = require("./models");
const { MemoryCredentialStore, FileCredentialStore } = require("./store");
const {
  EventBus,
  ErrorPolicy,
  OperationState,
  StreamEventKind,
  registerHook,
  route,
} = require("./events");
const { collection, allWithProjects } = require("./collections");
const { Message, MessageOperation } = require("./operation");
const {
  Models,
  normalizeModelSelection,
  ChatGPTModels,
  ClaudeModels,
  GeminiModels,
  GrokModels,
  defineChatGPTProvider,
  defineClaudeProvider,
  defineGeminiProvider,
  defineGrokProvider,
} = require("./providers");

const audioReader = Symbol("audioReader");
const interrupt = Symbol("interrupt");

function createEventQueue(onEvent = null) {
  let queue = [];
  let wake;
  let done = false;
  let failure = null;
  const notify = () => {
    wake?.();
    wake = undefined;
  };
  return {
    push(ev) {
      if (typeof onEvent === "function") onEvent(ev);
      queue.push(ev);
      notify();
    },
    finish(err = null) {
      if (err && !failure) failure = err;
      done = true;
      notify();
    },
    async *iterate(onAbortEarly, consumed) {
      try {
        while (!done || queue.length) {
          if (!queue.length) {
            await new Promise((resolve) => {
              wake = resolve;
            });
          }
          const batch = queue;
          queue = [];
          for (let i = 0; i < batch.length; i++) {
            const event = batch[i];
            batch[i] = undefined;
            consumed?.();
            yield event;
          }
        }
        if (failure) throw failure;
      } finally {
        if (!done && typeof onAbortEarly === "function") await onAbortEarly();
      }
    },
  };
}

function reader(generate) {
  const iterator = generate((stop) => {
    iterator[interrupt] = stop;
  });
  for (const method of ["return", "throw"]) {
    const original = iterator[method].bind(iterator);
    iterator[method] = (value) => {
      iterator[interrupt]?.();
      return original(value);
    };
  }
  return iterator;
}

function audioSink(onEvent, cancel) {
  if (typeof onEvent !== "function") throw new TypeError("Callback delivery requires onEvent");
  let failure;
  return {
    push(event) {
      if (failure) return;
      try {
        const result = onEvent(event);
        if (result?.then) {
          Promise.resolve(result).catch(() => {});
          throw new TypeError("Callback delivery requires a synchronous onEvent");
        }
      } catch (error) {
        failure = { error };
        cancel();
      }
    },
    check() {
      if (failure) throw failure.error;
    },
    finish() {},
    iterate() {
      throw new TypeError("Callback delivery has no iterator or replay buffer");
    },
  };
}

function acknowledge(token) {
  const batchSize = native.streamAckSize;
  let consumed = 0;
  return () => {
    if (++consumed === batchSize) {
      native.streamAckBatch(token._handle);
      consumed = 0;
    }
  };
}

async function* streamEvents(send, cancel, consumed) {
  const queue = createEventQueue();
  const run = send(queue.push).then(
    () => queue.finish(),
    (error) => queue.finish(error)
  );
  try {
    yield* queue.iterate(cancel, consumed);
  } finally {
    await run;
  }
}

const ProviderType = Object.freeze({
  Unknown: 0,
  ChatGPT: 1,
  Claude: 2,
  Gemini: 3,
  Grok: 4,
});

const Capability = Object.freeze({
  Chat: 1,
  Temporary: 2,
  History: 3,
  Rename: 4,
  Delete: 5,
  Auth: 6,
  Attachments: 7,
  Resources: 8,
  Projects: 9,
  ProjectCreate: 10,
  ProjectUpdate: 11,
  ProjectDelete: 12,
  ProjectMembership: 13,
  Models: 14,
  Effort: 15,
  MessageEdit: 16,
  MessageRetry: 17,
  ChatBranch: 18,
  WebSearch: 19,
  ImageGeneration: 20,
  DeepResearch: 21,
  Transcribe: 22,
  TemporaryMultiTurn: 23,
});

const LifecycleState = Object.freeze({
  Created: 0,
  Opening: 1,
  Open: 2,
  OpenFailed: 3,
  Closing: 4,
  Closed: 5,
  CloseFailed: 6,
});

const ToolKind = Object.freeze({
  None: 0,
  WebSearch: 1,
  ImageGeneration: 2,
  DeepResearch: 3,
});

const MessageAction = Object.freeze({
  Send: 0,
  Edit: 1,
  Retry: 2,
});

const AudioFormat = Object.freeze({
  Unknown: 0,
  Pcm16: 1,
  Wav: 2,
  Opus: 3,
  WebmOpus: 4,
  OggVorbis: 5,
  Mp4Aac: 6,
});

const TranscriptionEventKind = Object.freeze({
  SessionStarted: 1,
  SpeechStarted: 2,
  SpeechStopped: 3,
  Partial: 4,
  Final: 5,
  Done: 6,
  Warning: 7,
  Error: 8,
  ServerStopRequested: 9,
  SessionExpired: 10,
  Disconnected: 11,
});

const ResearchStatus = Object.freeze({
  Planning: 0,
  WaitingForApproval: 1,
  Running: 2,
  Paused: 3,
  Completed: 4,
  Cancelled: 5,
  Failed: 6,
});

const AUDIO_FORMAT_BY_NAME = Object.freeze({
  unknown: AudioFormat.Unknown,
  pcm16: AudioFormat.Pcm16,
  wav: AudioFormat.Wav,
  opus: AudioFormat.Opus,
  webm_opus: AudioFormat.WebmOpus,
  "webm-opus": AudioFormat.WebmOpus,
  ogg_vorbis: AudioFormat.OggVorbis,
  "ogg-vorbis": AudioFormat.OggVorbis,
  mp4_aac: AudioFormat.Mp4Aac,
  "mp4-aac": AudioFormat.Mp4Aac,
});

const asBuffer = (bytes) => (Buffer.isBuffer(bytes) ? bytes : Buffer.from(bytes));

function normalizeAudioConfig(config = {}) {
  const rawFormat = config?.format ?? AudioFormat.Pcm16;
  const format =
    typeof rawFormat === "string"
      ? AUDIO_FORMAT_BY_NAME[rawFormat.trim().toLowerCase()] ?? AudioFormat.Unknown
      : Number(rawFormat);
  return {
    format,
    sampleRateHz: Number(config?.sampleRateHz ?? config?.sampleRate ?? 16000),
    channels: Number(config?.channels ?? 1),
    bitsPerSample: Number(config?.bitsPerSample ?? 16),
    languageHint: String(config?.languageHint ?? config?.language ?? ""),
  };
}

function normalizeAttachments(attachments) {
  if (attachments === undefined || attachments === null) return undefined;
  if (!Array.isArray(attachments)) throw new TypeError("attachments must be an array");
  return attachments.map((item) => {
    if (typeof item === "string") return { path: item };
    if (!item || typeof item !== "object") {
      throw new TypeError("Each attachment must be a path string or object");
    }
    const out = {};
    if (item.path != null) out.path = String(item.path);
    if (item.name != null) out.name = String(item.name);
    else if (item.filename != null) out.name = String(item.filename);
    if (item.mimeType != null) out.mimeType = String(item.mimeType);
    else if (item.mime_type != null) out.mimeType = String(item.mime_type);
    if (item.data != null) {
      out.data = typeof item.data === "string" ? item.data : asBuffer(item.data);
    }
    return out;
  });
}

function parseChatPageFromRaw(provider, raw) {
  const parsed = safeParseJson(raw, {});
  if (Array.isArray(parsed) && !parsed.some((v) => v && typeof v === "object" && !Array.isArray(v))) {
    const first = parsed[0];
    const rows = Array.isArray(parsed[2])
      ? parsed[2]
      : first?.[0] === null && Array.isArray(first[1])
        ? first[1]
        : first;
    const items = [];
    for (const row of Array.isArray(rows) ? rows : []) {
      if (!Array.isArray(row) || typeof row[0] !== "string" || !row[0]) continue;
      items.push(
        new Chat(provider, { id: row[0], title: typeof row[1] === "string" ? row[1] : "", raw: row })
      );
    }
    return { items, nextCursor: (typeof parsed[1] === "string" && parsed[1]) || null, raw: parsed };
  }
  const arr =
    [parsed, parsed?.items, parsed?.conversations, parsed?.chats].find(
      (value) => Array.isArray(value) && value.length
    ) || [];
  return {
    items: arr.map((entry) => Chat.fromJson(provider, entry)).filter((c) => c.id),
    nextCursor: parsed?.cursor || parsed?.next_cursor || null,
    raw: parsed,
  };
}

const ASYNC_OP = {
  OPEN: 1,
  CLOSE: 2,
  MODELS_LIST: 3,
  CHATS_LIST_PAGE: 4,
  CHATS_GET: 5,
  CHATS_RENAME: 6,
  CHATS_DELETE: 7,
  CHATS_BRANCH: 8,
  PROJECTS_LIST_PAGE: 9,
  AUDIO_LIMITS: 10,
  RESEARCH_CANCEL: 11,
  CHATS_MOVE_TO_PROJECT: 12,
  CHATS_DOWNLOAD_RESOURCE: 13,
  PROJECTS_GET: 14,
  PROJECTS_CREATE: 15,
  PROJECTS_UPDATE: 16,
  PROJECTS_DELETE: 17,
  PROJECTS_ATT_LIST: 18,
  PROJECTS_ATT_UPLOAD: 19,
  PROJECTS_ATT_DELETE: 20,
  ACCOUNT_VERIFY: 21,
  CHATS_PREPARE: 22,
  PROJECTS_LIST_CHATS: 23,
  PROJECTS_OPTIONS: 24,
  RESEARCH_START: 25,
  RESEARCH_APPROVE: 26,
  RESEARCH_POLL: 27,
};

function wrapSync(fn) {
  return (...args) => {
    try {
      return fn(...args);
    } catch (err) {
      throw translateNativeError(err);
    }
  };
}

async function wrapAsync(promise) {
  try {
    return await promise;
  } catch (err) {
    throw translateNativeError(err);
  }
}

let _sharedRuntime = null;

class Runtime {
  constructor(workerThreads = 0) {
    this._handle = wrapSync(() => native.runtimeCreate(workerThreads))();
  }
  static shared() {
    if (!_sharedRuntime) _sharedRuntime = new Runtime();
    return _sharedRuntime;
  }
}

class CancelToken {
  constructor(handle = null) {
    this._handle = handle || wrapSync(() => native.cancelCreate())();
  }
  child() {
    return new CancelToken(wrapSync(() => native.cancelChild(this._handle))());
  }
  cancel() {
    native.cancelTrigger(this._handle);
  }
  isCancelled() {
    return native.cancelIsCancelled(this._handle);
  }
}

function loadBrowserAuthAddon() {
  try {
    return require("@webai-provider/browser-auth");
  } catch {
    const sibling = path.resolve(__dirname, "..", "browser-auth", "index.js");
    if (existsSync(sibling)) return require(sibling);
    throw new ProfileDependencyError(
      "Install '@webai-provider/browser-auth' for browser profile, CDP, and interactive login support.",
      { status: 403, code: "profile_dependency" }
    );
  }
}

function cookiesToRecord(input) {
  if (Array.isArray(input)) {
    const out = {};
    for (const c of input) {
      if (c && c.name && c.value !== undefined && c.value !== "") {
        out[String(c.name)] = String(c.value);
      }
    }
    return out;
  }
  if (input instanceof Map) {
    const out = {};
    for (const [k, v] of input.entries()) {
      if (k && v !== undefined && v !== "") out[String(k)] = String(v);
    }
    return out;
  }
  return input && typeof input === "object" ? input : {};
}

class Account {
  constructor(runtime, provider, cookies, options = {}) {
    this._handle = wrapSync(() =>
      native.accountCreate(
        runtime._handle,
        provider,
        cookiesToRecord(cookies),
        options.id ?? "",
        options.name ?? "",
        options.isActive ?? true
      )
    )();
  }
  static fromCookies(provider, cookies, options = {}) {
    const rt = options.runtime || Runtime.shared();
    return new Account(rt, provider, cookies, options);
  }
  static async fromStore(storeOrPath, provider, id, options = {}) {
    const store =
      typeof storeOrPath === "string" ? new FileCredentialStore(storeOrPath) : storeOrPath;
    const providerKey =
      typeof provider === "number" ? native.providerName(provider) : String(provider).toLowerCase();
    const found = await store.load(providerKey, id);
    if (!found) {
      throw new ProfileSessionNotFoundError(
        `No stored session found for ${providerKey}:${id}`,
        { status: 402, code: "profile_session_not_found", provider: providerKey }
      );
    }
    return Account.fromCookies(provider, found.cookies, {
      ...options,
      id: options.id ?? found.id,
      name: options.name ?? (found.name || undefined),
    });
  }
  static async defaultBrowser() {
    const ba = loadBrowserAuthAddon();
    const profiles = await ba.listProfiles();
    return profiles[0]?.browser ?? null;
  }
  static async listProfiles(browser = "") {
    const ba = loadBrowserAuthAddon();
    return ba.listProfiles(browser);
  }
  static async fromBrowser(provider, options = {}) {
    const ba = loadBrowserAuthAddon();
    const extracted = await ba.extractCookies(
      provider,
      options.browser ?? "",
      options.profile ?? ""
    );
    return Account.fromCookies(provider, extracted, options);
  }
  static async fromCdp(provider, cdpHttpUrl, options = {}) {
    const ba = loadBrowserAuthAddon();
    const extracted = await ba.cdpExtractCookies(
      provider,
      cdpHttpUrl,
      options.timeoutMs ?? 10000
    );
    return Account.fromCookies(provider, extracted, options);
  }
  static async fromLogin(provider, options = {}) {
    const ba = loadBrowserAuthAddon();
    const extracted = await ba.loginInteractive(provider, {
      browserSelector: options.browser ?? "",
      profileId: options.profile ?? "",
      timeoutMs: options.timeoutMs ?? 120000,
      headless: Boolean(options.headless),
    });
    return Account.fromCookies(provider, extracted, options);
  }
  get id() {
    return native.accountInfo(this._handle).id;
  }
  get provider() {
    return native.accountInfo(this._handle).provider;
  }
  sessionFingerprint() {
    return wrapSync(() => native.accountFingerprint(this._handle))();
  }
}

class SseDecoder {
  constructor(options = {}) {
    this._handle = wrapSync(() =>
      native.sseCreate(
        options.maxEventBytes ?? 2_000_000,
        options.maxDataLines ?? 65_536,
        options.strictUtf8 ?? false
      )
    )();
  }
  feed(chunk, finalChunk = false) {
    const buf = asBuffer(chunk);
    return wrapSync(() => native.sseFeed(this._handle, buf, Boolean(finalChunk)))();
  }
}

class JspbDecoder {
  constructor(options = {}) {
    this._handle = wrapSync(() =>
      native.jspbCreate(
        options.prefix ?? "",
        options.maxFrameUnits ?? 8 * 1024 * 1024,
        options.lengthIncludesSeparator ?? false
      )
    )();
  }
  feed(chunk, finalChunk = false) {
    const buf = asBuffer(chunk);
    return wrapSync(() => native.jspbFeed(this._handle, buf, Boolean(finalChunk)))();
  }
}

class SentinelRuntime {
  constructor() {
    this._handle = wrapSync(() => native.sentinelCreate())();
  }
  buildRequirementToken(persona = "chatgpt-web", flow = "chatgpt_web_generic", userAgent = "") {
    return wrapSync(() =>
      native.sentinelBuildRequirementToken(
        this._handle,
        String(persona),
        String(flow),
        String(userAgent)
      )
    )();
  }
  solveChallenge(reqJson, userAgent = "", cachedToken = "") {
    const reqStr = typeof reqJson === "string" ? reqJson : JSON.stringify(reqJson ?? {});
    const out = wrapSync(() =>
      native.sentinelSolveChallenge(this._handle, reqStr, String(userAgent), String(cachedToken))
    )();
    return safeParseJson(out, {});
  }
  clear() {
    native.sentinelClear(this._handle);
  }
}

class AudioStream {
  constructor(handle, eventQueue, parseResult = false, cleanup = null) {
    this._handle = handle;
    this._eventQueue = eventQueue;
    this._parseResult = parseResult;
    this._cleanup = cleanup;
    this._closed = false;
  }
  push(chunk) {
    const pushed = wrapAsync(native.audioStreamPush(this._handle, asBuffer(chunk)));
    if (!this._eventQueue.check) return pushed;
    return pushed.then(
      () => this._eventQueue.check(),
      (error) => {
        this._eventQueue.check();
        throw error;
      }
    );
  }
  async finish() {
    try {
      const raw = await wrapAsync(native.audioStreamFinish(this._handle));
      this._closed = true;
      this._eventQueue.finish();
      this._eventQueue.check?.();
      return this._parseResult ? parseTranscriptionResult(raw) : raw;
    } catch (err) {
      this._closed = true;
      this._eventQueue.finish(err);
      this._eventQueue.check?.();
      throw err;
    } finally {
      if (this._cleanup) this._cleanup();
    }
  }
  async cancel() {
    try {
      await wrapAsync(native.audioStreamCancel(this._handle));
    } finally {
      this._closed = true;
      this._eventQueue.finish();
      if (this._cleanup) this._cleanup();
    }
  }
  [Symbol.asyncIterator]() {
    return this._eventQueue.iterate(() => {
      if (!this._closed) return this.cancel().catch(() => {});
    });
  }
  async [Symbol.asyncDispose]() {
    if (!this._closed) await this.cancel().catch(() => {});
  }
}

class Audio {
  constructor(client) {
    this._client = client;
  }

  inspect(audioBytes, options = {}) {
    const rawFormat = options?.format ?? AudioFormat.Unknown;
    const format =
      typeof rawFormat === "string"
        ? AUDIO_FORMAT_BY_NAME[rawFormat.trim().toLowerCase()] ?? AudioFormat.Unknown
        : Number(rawFormat);
    const json = wrapSync(() =>
      native.audioInspect(
        asBuffer(audioBytes),
        String(options?.filename ?? ""),
        format,
        Number(options?.sampleRateHz ?? options?.sampleRate ?? 0),
        Number(options?.channels ?? 0)
      )
    )();
    return safeParseJson(json, {});
  }

  validate(audioBytes, options = {}) {
    const rawFormat = options?.format ?? AudioFormat.Unknown;
    const format =
      typeof rawFormat === "string"
        ? AUDIO_FORMAT_BY_NAME[rawFormat.trim().toLowerCase()] ?? AudioFormat.Unknown
        : Number(rawFormat);
    const provider =
      typeof this._client?.provider === "function"
        ? this._client.provider()
        : (this._client?.provider ?? "");
    const json = wrapSync(() =>
      native.audioValidate(
        provider,
        asBuffer(audioBytes),
        String(options?.filename ?? ""),
        format,
        Number(options?.sampleRateHz ?? options?.sampleRate ?? 0),
        Number(options?.channels ?? 0)
      )
    )();
    return safeParseJson(json, {});
  }

  async limits() {
    return parseAudioLimits(await this._client.audio.limits());
  }

  openStream(config = {}, onEventOrOptions = {}) {
    const opts =
      typeof onEventOrOptions === "function"
        ? { onEvent: onEventOrOptions, _parseResult: true }
        : { ...onEventOrOptions, _parseResult: true };
    return this._client.audio.openStream(config, opts);
  }

  async transcribe(audioBytes, config = {}, options = {}) {
    return parseTranscriptionResult(await this._client.audio.transcribe(audioBytes, config, options));
  }

  transcribeStream(audioBytes, config = {}, options = {}) {
    const self = this;
    return reader(async function* (onStop) {
      const queue = createEventQueue(options?.onEvent);
      let consumed;
      let token;
      let output;
      let failed = false;
      const cancel = () => token?.cancel();
      const dispatch = (ev) => {
        if (failed) return;
        try {
          queue.push(ev);
        } catch (error) {
          failed = true;
          queue.finish(error);
          cancel();
        }
      };
      const run = self._client.audio
        .transcribeStream(audioBytes, config, dispatch, {
          ...options,
          [audioReader](child) {
            token = child;
            consumed = acknowledge(child);
            onStop(cancel);
          },
        })
        .then(
          (raw) => {
            output = raw;
            queue.finish();
          },
          (error) => queue.finish(error)
        );
      try {
        yield* queue.iterate(cancel, () => consumed?.());
        return parseTranscriptionResult(output);
      } finally {
        onStop(null);
        await run;
      }
    });
  }
}

class _NativeClient {
  constructor(runtime, account, options = {}) {
    this._handle = wrapSync(() =>
      native.clientCreate(
        runtime._handle,
        account._handle,
        options.originOverride ?? "",
        options.allowPrivateIps ?? false,
        options.verifyTls ?? true,
        options.connectTimeoutMs ?? 0,
        options.readTimeoutMs ?? 0,
        options.proxyUrl ?? ""
      )
    )();

    const readers = (this._readers = new Set());
    const streamToken = (opts) => {
      let token;
      if (opts.cancelToken == null) token = new CancelToken();
      else if (opts.cancelToken instanceof CancelToken) token = opts.cancelToken.child();
      else throw new TypeError("cancelToken must be a CancelToken");

      let cleanup = null;
      if (opts.signal) {
        const signal = opts.signal;
        if (signal.aborted) {
          token.cancel();
        } else if (typeof signal.addEventListener === "function") {
          const onAbort = () => token.cancel();
          signal.addEventListener("abort", onAbort, { once: true });
          cleanup = () => signal.removeEventListener("abort", onAbort);
        }
      }
      return { token, cleanup };
    };

    const send = async (prompt, onEvent, opts, tokenInfo) => {
      const { token, cleanup } = tokenInfo;
      if (typeof prompt !== "string" || typeof onEvent !== "function") {
        if (cleanup) cleanup();
        throw new TypeError("Expected a prompt string and an event callback");
      }
      const chatId = opts.chatId ?? "";
      let sel;
      try {
        sel = normalizeModelSelection(opts.model, opts.effort);
      } catch (err) {
        if (cleanup) cleanup();
        throw err;
      }
      const model = sel.model;
      const effort = sel.effort;
      const tool = opts.tool ?? ToolKind.None;
      const temporary = opts.temporary ?? false;
      const action = opts.action ?? MessageAction.Send;
      const targetMessageId = opts.targetMessageId ?? "";
      const toolTimeoutMs = opts.toolTimeoutMs ?? 0;
      const projectId = opts.projectId ?? "";
      if (typeof chatId !== "string") {
        if (cleanup) cleanup();
        throw new TypeError("chatId must be a string");
      }
      if (typeof targetMessageId !== "string" || typeof projectId !== "string") {
        if (cleanup) cleanup();
        throw new TypeError("targetMessageId and projectId must be strings");
      }
      if (typeof temporary !== "boolean") {
        if (cleanup) cleanup();
        throw new TypeError("temporary must be a boolean");
      }
      if (!Number.isInteger(tool) || tool < ToolKind.None || tool > ToolKind.DeepResearch) {
        if (cleanup) cleanup();
        throw new TypeError("Expected a valid ToolKind");
      }
      let attachments;
      try {
        attachments = normalizeAttachments(opts.attachments);
      } catch (err) {
        if (cleanup) cleanup();
        throw err;
      }
      let failure;
      const dispatch = (event) => {
        try {
          return onEvent(event);
        } catch (error) {
          failure = { error };
          return false;
        }
      };
      try {
        return await native.clientSendStream(
          this._handle,
          prompt,
          dispatch,
          chatId,
          model,
          effort,
          tool,
          temporary,
          token._handle,
          action,
          targetMessageId,
          toolTimeoutMs,
          projectId,
          attachments,
          tokenInfo.iterator === true
        );
      } catch (err) {
        throw failure ? failure.error : translateNativeError(err);
      } finally {
        if (cleanup) cleanup();
      }
    };

    this.chats = {
      sendStream: async (prompt, onEvent, opts = {}) =>
        send(prompt, onEvent, opts, streamToken(opts)),
      stream: (prompt, opts = {}) =>
        reader(async function* (onStop) {
          const tokenInfo = streamToken(opts);
          const { token } = tokenInfo;
          onStop(() => token.cancel());
          tokenInfo.iterator = true;
          readers.add(token);
          try {
            yield* streamEvents(
              (emit) => send(prompt, emit, opts, tokenInfo).finally(() => readers.delete(token)),
              () => token.cancel(),
              acknowledge(token)
            );
          } finally {
            onStop(null);
            readers.delete(token);
          }
        }),
      listPage: (cursor = "", limit = 50) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_LIST_PAGE, cursor, "", limit, false)
        ),
      get: (chatId) =>
        wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_GET, chatId, "", 0, false)),
      prepare: (chatId = "") =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_PREPARE, chatId || "", "", 0, false)
        ),
      rename: (chatId, title) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_RENAME, chatId, title, 0, false)
        ),
      delete: (chatId) =>
        wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_DELETE, chatId, "", 0, false)),
      branch: (chatId, messageId) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_BRANCH, chatId, messageId, 0, false)
        ),
      moveToProject: (chatId, projectId = "") =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.CHATS_MOVE_TO_PROJECT,
            chatId,
            projectId || "",
            0,
            false
          )
        ),
      downloadResource: (chatId, resourceUri) =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.CHATS_DOWNLOAD_RESOURCE,
            chatId,
            resourceUri,
            0,
            false
          )
        ),
    };

    this.models = {
      list: (forceRefresh = false) =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.MODELS_LIST,
            "",
            "",
            0,
            Boolean(forceRefresh)
          )
        ),
    };

    this.projects = {
      listPage: (cursor = "", limit = 50) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.PROJECTS_LIST_PAGE, cursor, "", limit, false)
        ),
      listChats: (projectId, cursor = "", limit = 50) =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.PROJECTS_LIST_CHATS,
            projectId,
            cursor,
            limit,
            false
          )
        ),
      options: () =>
        wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.PROJECTS_OPTIONS, "", "", 0, false)),
      get: (projectId) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.PROJECTS_GET, projectId, "", 0, false)
        ),
      create: (name, instructions = "", opts = {}) =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.PROJECTS_CREATE,
            name,
            instructions,
            0,
            typeof opts?.memoryShare === "boolean" ? opts.memoryShare : undefined
          )
        ),
      update: (projectId, name = "", instructions = "") =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.PROJECTS_UPDATE,
            projectId,
            name,
            0,
            false,
            instructions
          )
        ),
      delete: (projectId) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.PROJECTS_DELETE, projectId, "", 0, false)
        ),
      listAttachments: (projectId) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.PROJECTS_ATT_LIST, projectId, "", 0, false)
        ),
      uploadAttachment: (projectId, filename, data, mimeType = "application/octet-stream") =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.PROJECTS_ATT_UPLOAD,
            projectId,
            filename,
            0,
            false,
            mimeType,
            asBuffer(data)
          )
        ),
      deleteAttachment: (projectId, attachmentId) =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.PROJECTS_ATT_DELETE,
            projectId,
            attachmentId,
            0,
            false
          )
        ),
    };

    this.audio = {
      limits: () =>
        wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.AUDIO_LIMITS, "", "", 0, false)),
      openStream: async (config = {}, onEventOrOptions = {}, cancelTokenOpt = null) => {
        const opts =
          typeof onEventOrOptions === "function"
            ? { onEvent: onEventOrOptions, cancelToken: cancelTokenOpt }
            : onEventOrOptions || {};
        const tokenInfo = streamToken(opts);
        try {
          if (opts.delivery != null && !["callback", "iterator"].includes(opts.delivery)) {
            throw new TypeError("Invalid audio delivery mode");
          }
          const eq =
            opts.delivery === "callback"
              ? audioSink(opts.onEvent, () => tokenInfo.token.cancel())
              : createEventQueue(opts.onEvent || null);
          const handle = await wrapAsync(
            native.audioOpenStream(
              this._handle,
              normalizeAudioConfig(config),
              (ev) => eq.push(ev),
              tokenInfo.token._handle
            )
          );
          return new AudioStream(handle, eq, Boolean(opts._parseResult), tokenInfo.cleanup);
        } catch (err) {
          if (tokenInfo.cleanup) tokenInfo.cleanup();
          throw err;
        }
      },
      transcribe: async (audioBytes, config = {}, opts = {}) => {
        const tokenInfo = streamToken(opts || {});
        try {
          return await wrapAsync(
            native.audioTranscribe(
              this._handle,
              asBuffer(audioBytes),
              normalizeAudioConfig(config),
              tokenInfo.token._handle
            )
          );
        } finally {
          if (tokenInfo.cleanup) tokenInfo.cleanup();
        }
      },
      transcribeStream: async (audioBytes, config = {}, onEvent = () => {}, opts = {}) => {
        const tokenInfo = streamToken(opts || {});
        const rdr = opts?.[audioReader];
        try {
          if (rdr) {
            readers.add(tokenInfo.token);
            rdr(tokenInfo.token);
          }
          return await wrapAsync(
            native.audioTranscribeStream(
              this._handle,
              asBuffer(audioBytes),
              normalizeAudioConfig(config),
              onEvent,
              tokenInfo.token._handle,
              Boolean(rdr)
            )
          );
        } finally {
          if (rdr) readers.delete(tokenInfo.token);
          if (tokenInfo.cleanup) tokenInfo.cleanup();
        }
      },
    };

    this.research = {
      start: async (prompt, { chatId = "", modelId = "", cancelToken, signal } = {}) => {
        const tokenInfo = streamToken({ cancelToken, signal });
        try {
          return await wrapAsync(
            native.clientAsyncCall(
              this._handle,
              ASYNC_OP.RESEARCH_START,
              prompt,
              chatId,
              0,
              false,
              modelId,
              undefined,
              tokenInfo.token._handle
            )
          );
        } finally {
          if (tokenInfo.cleanup) tokenInfo.cleanup();
        }
      },
      approve: async (sessionId, { chatId = "", cancelToken, signal } = {}) => {
        const tokenInfo = streamToken({ cancelToken, signal });
        try {
          return await wrapAsync(
            native.clientAsyncCall(
              this._handle,
              ASYNC_OP.RESEARCH_APPROVE,
              sessionId,
              chatId,
              0,
              false,
              "",
              undefined,
              tokenInfo.token._handle
            )
          );
        } finally {
          if (tokenInfo.cleanup) tokenInfo.cleanup();
        }
      },
      poll: async (sessionId, { chatId = "", cancelToken, signal } = {}) => {
        const tokenInfo = streamToken({ cancelToken, signal });
        try {
          return await wrapAsync(
            native.clientAsyncCall(
              this._handle,
              ASYNC_OP.RESEARCH_POLL,
              sessionId,
              chatId,
              0,
              false,
              "",
              undefined,
              tokenInfo.token._handle
            )
          );
        } finally {
          if (tokenInfo.cleanup) tokenInfo.cleanup();
        }
      },
      cancel: (sessionId) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.RESEARCH_CANCEL, sessionId, "", 0, false)
        ),
    };
  }

  verifyAccount() {
    return wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.ACCOUNT_VERIFY, "", "", 0, false));
  }

  open() {
    return wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.OPEN, "", "", 0, false));
  }

  close() {
    for (const token of this._readers) token.cancel();
    return wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.CLOSE, "", "", 0, false));
  }

  lifecycleState() {
    return native.clientSyncInfo(this._handle).lifecycleState;
  }

  provider() {
    return native.clientSyncInfo(this._handle).provider;
  }

  hasCapability(cap) {
    return native.clientSyncInfo(this._handle, cap).hasCapability;
  }

  async [Symbol.asyncDispose]() {
    if (this.lifecycleState() === LifecycleState.Open) {
      await this.close();
    }
  }
}

class WebAIProvider extends EventEmitter {
  addHook(hook) {
    return registerHook(this._hooks, hook);
  }

  constructor(nativeClient, account) {
    super();
    this._client = nativeClient;
    this.account = account;

    const self = this;

    this.events = new EventBus();
    this._operations = new Set();
    this._hooks = new Set();

    const sendOutcome = (ev) => {
      if (ev?.kind === StreamEventKind.StatusTerminal) {
        if (ev.operationState === OperationState.Failed) return "chat.send.failed";
        if (ev.operationState === OperationState.Cancelled) return "chat.send.cancelled";
      }
      return "chat.send.completed";
    };

    const collectStream = async (prompt, options = {}, events = [], record) => {
      this.emit("send", { prompt, options });
      if (!record) this.events.publish("chat.send.started", options.chatId);
      try {
        const timing = await this._client.chats.sendStream(
          prompt,
          (ev) => {
            if (record) {
              if (!record(ev)) return false;
            } else {
              events.push(ev);
            }
            route(this, ev, options.chatId);
          },
          options
        );
        const response = Response.fromEvents(events, timing, StreamEventKind, this, options.chatId);
        if (!record) {
          this.events.publish(sendOutcome(events.at(-1)), response.chatId || options.chatId);
        }
        return response;
      } catch (err) {
        if (!record) {
          this.events.publish(
            err?.status === 7 ? "chat.send.cancelled" : "chat.send.failed",
            options.chatId
          );
        }
        if (this.listenerCount("error") > 0) this.emit("error", err);
        throw err;
      }
    };

    this.chats = {
      send: (prompt, options = {}) => collectStream(prompt, options),
      ask: (prompt, options = {}) => this.chats.chat(options.chatId ?? "").ask(prompt, options),
      _operation: (message, options, onSuccess) =>
        new MessageOperation(
          message,
          options.signal,
          onSuccess,
          this._operations,
          (signal, events, context, record) =>
            collectStream(
              message.text,
              {
                ...options,
                signal,
                model: context.model,
                effort: context.effort,
              },
              events,
              record
            ),
          options
        ),
      stream: (prompt, options = {}) =>
        reader(async function* (onStop) {
          self.emit("send", { prompt, options });
          self.events.publish("chat.send.started", options.chatId);
          let terminal = "chat.send.cancelled";
          try {
            const stream = self._client.chats.stream(prompt, options);
            onStop(() => stream[interrupt]?.());
            let outcome = "chat.send.completed";
            for await (const ev of stream) {
              outcome = sendOutcome(ev);
              route(self, ev, options.chatId);
              yield ev;
            }
            terminal = outcome;
          } catch (err) {
            if (err?.status !== 7) terminal = "chat.send.failed";
            if (self.listenerCount("error") > 0) self.emit("error", err);
            throw err;
          } finally {
            onStop(null);
            self.events.publish(terminal, options.chatId);
          }
        }),
      edit: (chatId, messageId, newPrompt, options = {}) =>
        collectStream(newPrompt, {
          ...options,
          chatId,
          action: MessageAction.Edit,
          targetMessageId: messageId,
        }),
      retry: (chatId, messageId, options = {}) =>
        collectStream("", {
          ...options,
          chatId,
          action: MessageAction.Retry,
          targetMessageId: messageId,
        }),
      chat: (chatId) => new Chat(this, { id: chatId }),
      prepare: async (chatId = "") =>
        Chat.fromJson(this, await this._client.chats.prepare(chatId)),
      get: async (chatId) => Chat.fromJson(this, await this._client.chats.get(chatId), chatId),
      list: async ({ cursor = "", limit = 50 } = {}) =>
        parseChatPageFromRaw(this, await this._client.chats.listPage(cursor, limit)),
      rename: (chatId, title) => this._client.chats.rename(chatId, title),
      delete: (chatId) => this._client.chats.delete(chatId),
      branch: async (chatId, messageId) =>
        Chat.fromJson(this, await this._client.chats.branch(chatId, messageId)),
      moveToProject: (chatId, projectId = null) =>
        this._client.chats.moveToProject(chatId, projectId || ""),
      download: (chatId, resourceUri) => this._client.chats.downloadResource(chatId, resourceUri),
    };

    const observe = (group, key, name, ids) => {
      const action = group[key];
      group[key] = async (...args) => {
        const value = await action(...args);
        const [resourceId, relatedId] = ids(value, ...args);
        this.events.publish(name, resourceId, relatedId);
        return value;
      };
    };
    const target = (_, id) => [id];
    const resultId = (value, id) => [value.id || id];
    observe(this.chats, "prepare", "chat.prepared", resultId);
    observe(this.chats, "rename", "chat.updated", target);
    observe(this.chats, "delete", "chat.deleted", target);
    observe(this.chats, "branch", "chat.branched", (chat, id) => [id, chat.id]);
    observe(this.chats, "moveToProject", "chat.moved", (_, id, project) => [id, project]);

    Object.assign(this.chats, collection(this.chats.list));
    this.chats.allWithProjects = (options) => allWithProjects(this, options, Capability.Projects);

    this.models = {
      catalog: async (forceRefresh = false) =>
        ModelCatalog.fromJson(await this._client.models.list(forceRefresh)),
      list: async (forceRefresh = false) => {
        const cat = ModelCatalog.fromJson(await this._client.models.list(forceRefresh));
        return cat.models;
      },
      find: async (query = "", forceRefresh = false) => {
        const cat = ModelCatalog.fromJson(await this._client.models.list(forceRefresh));
        return cat.find(query);
      },
    };

    this.projects = {
      list: async ({ cursor = "", limit = 50 } = {}) => {
        const raw = await this._client.projects.listPage(cursor, limit);
        const parsed = safeParseJson(raw, {});
        const arr =
          [parsed, parsed?.items, parsed?.workspaces, parsed?.projects].find(
            (value) => Array.isArray(value) && value.length
          ) || [];
        const items = arr.map((entry) => Project.fromJson(this, entry)).filter((p) => p.id);
        return {
          items,
          nextCursor: parsed?.cursor || parsed?.next_cursor || null,
          raw: parsed,
        };
      },
      listChats: async (projectId, { cursor = "", limit = 50 } = {}) =>
        parseChatPageFromRaw(this, await this._client.projects.listChats(projectId, cursor, limit)),
      options: async () => safeParseJson(await this._client.projects.options(), {}),
      get: async (projectId) => Project.fromJson(this, await this._client.projects.get(projectId)),
      create: async (name, instructions = "", options = {}) =>
        Project.fromJson(this, await this._client.projects.create(name, instructions, options)),
      update: async (projectId, { name = "", instructions = "" } = {}) =>
        Project.fromJson(this, await this._client.projects.update(projectId, name, instructions)),
      delete: (projectId) => this._client.projects.delete(projectId),
      listAttachments: async (projectId) =>
        parseAttachmentList(await this._client.projects.listAttachments(projectId)),
      uploadAttachment: async (projectId, filename, data, mimeType = "application/octet-stream") =>
        parseAttachment(
          await this._client.projects.uploadAttachment(projectId, filename, data, mimeType)
        ),
      deleteAttachment: (projectId, attachmentId) =>
        this._client.projects.deleteAttachment(projectId, attachmentId),
    };

    observe(this.projects, "create", "project.created", (value) => [value.id]);
    observe(this.projects, "update", "project.updated", resultId);
    observe(this.projects, "delete", "project.deleted", target);
    observe(this.projects, "uploadAttachment", "project.attachment.added", (file, id) => [id, file.id]);
    observe(this.projects, "deleteAttachment", "project.attachment.removed", (_, id, file) => [id, file]);
    Object.assign(this.projects, collection(this.projects.list));

    this.audio = new Audio(this._client);

    this.research = {
      start: async (prompt, options = {}) =>
        parseResearchSession(await this._client.research.start(prompt, options)),
      approve: async (sessionId, options = {}) =>
        parseResearchSession(await this._client.research.approve(sessionId, options)),
      poll: async (sessionId, options = {}) =>
        parseResearchSession(await this._client.research.poll(sessionId, options)),
      cancel: (sessionId) => this._client.research.cancel(sessionId),
      wait: (session, options) => waitResearch(this.research, session, options),
    };
  }

  async verifyAccount() {
    return safeParseJson(await this._client.verifyAccount(), {});
  }

  static _instantiate(provider, cookies, options = {}) {
    const rt = options.runtime || Runtime.shared();
    const account =
      cookies instanceof Account
        ? cookies
        : new Account(rt, provider, cookies, options.accountOptions);
    const client = new _NativeClient(rt, account, options);
    const pname = account.provider;
    const Sub = CONCRETE_PROVIDERS[pname] || WebAIProvider;
    return new Sub(client, account);
  }

  static create(provider, cookies, options = {}) {
    return WebAIProvider._instantiate(provider, cookies, options);
  }

  static async open(provider, cookies, options = {}) {
    const instance = WebAIProvider.create(provider, cookies, options);
    await instance.open();
    return instance;
  }

  static async _finishFactory(provider, account, options = {}) {
    return options.open === false
      ? WebAIProvider.create(provider, account, options)
      : WebAIProvider.open(provider, account, options);
  }

  static async fromBrowser(provider, options = {}) {
    const account = await Account.fromBrowser(provider, options);
    return WebAIProvider._finishFactory(provider, account, options);
  }

  static async fromCdp(provider, cdpHttpUrl, options = {}) {
    const account = await Account.fromCdp(provider, cdpHttpUrl, options);
    return WebAIProvider._finishFactory(provider, account, options);
  }

  static async fromLogin(provider, options = {}) {
    const account = await Account.fromLogin(provider, options);
    return WebAIProvider._finishFactory(provider, account, options);
  }

  static async fromStore(storeOrPath, provider, id, options = {}) {
    const account = await Account.fromStore(storeOrPath, provider, id, options);
    return WebAIProvider._finishFactory(provider, account, options);
  }

  async open() {
    await this._client.open();
    this.emit("open", { provider: this.provider() });
  }

  async close() {
    for (const op of this._operations) op.cancel();
    await this._client.close();
    this.emit("close", { provider: this.provider() });
  }

  lifecycleState() {
    return this._client.lifecycleState();
  }

  provider() {
    return this._client.provider();
  }

  hasCapability(cap) {
    return this._client.hasCapability?.(cap);
  }

  async [Symbol.asyncDispose]() {
    if (this.lifecycleState() === LifecycleState.Open) {
      await this.close();
    }
  }
}

const ChatGPTWebAIProvider = defineChatGPTProvider(WebAIProvider);
const ClaudeWebAIProvider = defineClaudeProvider(WebAIProvider);
const GeminiWebAIProvider = defineGeminiProvider(WebAIProvider);
const GrokWebAIProvider = defineGrokProvider(WebAIProvider);

const CONCRETE_PROVIDERS = {
  chatgpt: ChatGPTWebAIProvider,
  claude: ClaudeWebAIProvider,
  gemini: GeminiWebAIProvider,
  grok: GrokWebAIProvider,
};

const abiVersion = () => native.abiVersion();
const versionString = () => native.versionString();
const cookiePolicyInfo = wrapSync((p) => native.cookiePolicyInfo(p));
const cookiePolicyValidate = wrapSync((p, c) => native.cookiePolicyValidate(p, c));
const parseRetryAfterMs = wrapSync((v, now) =>
  now === undefined ? native.parseRetryAfterMs(v) : native.parseRetryAfterMs(v, now)
);
const lz4Compress = wrapSync((bytes) => native.lz4Compress(asBuffer(bytes)));
const lz4Decompress = wrapSync((bytes, max) => native.lz4Decompress(asBuffer(bytes), max));
const sentinelFnv1aUtf8 = wrapSync((s) => native.sentinelFnv1aUtf8(s));
const markdownScanLinks = wrapSync((md, maxLinks = 100, maxLabelChars = 256) =>
  safeParseJson(native.markdownScanLinks(String(md), maxLinks, maxLabelChars), [])
);

module.exports = {
  ProviderType,
  Capability,
  LifecycleState,
  OperationState,
  StreamEventKind,
  ToolKind,
  MessageAction,
  AudioFormat,
  TranscriptionEventKind,
  ResearchStatus,
  ErrorPolicy,
  EventBus,
  Models,
  ChatGPTModels,
  ClaudeModels,
  GeminiModels,
  GrokModels,
  Runtime,
  CancelToken,
  Account,
  Audio,
  AudioStream,
  SentinelRuntime,
  WebAIProvider,
  ChatGPTWebAIProvider,
  ClaudeWebAIProvider,
  GeminiWebAIProvider,
  GrokWebAIProvider,
  Chat,
  Project,
  Message,
  MessageOperation,
  Artifact,
  Response,
  ModelCatalog,
  MemoryCredentialStore,
  FileCredentialStore,
  SseDecoder,
  JspbDecoder,
  abiVersion,
  versionString,
  cookiePolicyInfo,
  cookiePolicyValidate,
  parseRetryAfterMs,
  lz4Compress,
  lz4Decompress,
  sentinelFnv1aUtf8,
  markdownScanLinks,
  streamEvents,
  ...require("./errors"),
};
