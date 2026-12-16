"use strict";

const path = require("node:path");
const { existsSync } = require("node:fs");
const { EventEmitter } = require("node:events");
const { translateNativeError } = require("./errors");
const {
  safeParseJson,
  Response,
  ModelCatalog,
  Chat,
  Project,
  parseAttachment,
  parseAttachmentList,
  parseAudioLimits,
} = require("./models");
const { MemoryCredentialStore, FileCredentialStore } = require("./store");

function loadNative() {
  const pkgRoot = path.resolve(__dirname, "..", "..", "..");
  const candidates = [
    path.join(pkgRoot, "prebuilds", `${process.platform}-${process.arch}`, "webaiprovider_native.node"),
    path.join(pkgRoot, "build", "Release", "webaiprovider_native.node"),
    path.join(pkgRoot, "build", "Debug", "webaiprovider_native.node"),
  ];
  for (const cand of candidates) {
    if (existsSync(cand)) return require(cand);
  }
  return require(candidates[1]);
}

const native = loadNative();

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

const OperationState = Object.freeze({
  Pending: 0,
  Preparing: 1,
  Sending: 2,
  Streaming: 3,
  Completed: 4,
  Failed: 5,
  Cancelled: 6,
});

const StreamEventKind = Object.freeze({
  ThinkingBegin: 1,
  ThinkingDelta: 2,
  ThinkingReplace: 3,
  ThinkingEnd: 4,
  OutputBegin: 5,
  OutputDelta: 6,
  OutputReplace: 7,
  OutputEnd: 8,
  GenerationEnd: 9,
  VerificationBegin: 10,
  ResponsePartsResolved: 11,
  SourceDiscovered: 12,
  ArtifactDiscovered: 13,
  ResearchPlanReady: 14,
  ResearchProgress: 15,
  ToolEvent: 16,
  StatusTerminal: 17,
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

class Account {
  constructor(runtime, provider, cookies, options = {}) {
    this._handle = wrapSync(() =>
      native.accountCreate(
        runtime._handle,
        provider,
        cookies,
        options.id ?? "",
        options.name ?? "",
        options.isActive ?? true
      )
    )();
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

class Client {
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

    const streamToken = (options) => {
      let token;
      if (options.cancelToken == null) token = new CancelToken();
      else if (options.cancelToken instanceof CancelToken) token = options.cancelToken.child();
      else throw new TypeError("cancelToken must be a CancelToken");

      let cleanup = null;
      if (options.signal) {
        const signal = options.signal;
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
    const send = async (prompt, onEvent, options, tokenInfo) => {
      const { token, cleanup } = tokenInfo;
      if (typeof prompt !== "string" || typeof onEvent !== "function") {
        if (cleanup) cleanup();
        throw new TypeError("Expected a prompt string and an event callback");
      }
      const chatId = options.chatId ?? "";
      const model = options.model ?? "";
      const effort = options.effort ?? "";
      const tool = options.tool ?? ToolKind.None;
      const temporary = options.temporary ?? false;
      const action = options.action ?? MessageAction.Send;
      const targetMessageId = options.targetMessageId ?? "";
      if (typeof chatId !== "string" || typeof model !== "string" || typeof effort !== "string") {
        if (cleanup) cleanup();
        throw new TypeError("chatId, model and effort must be strings");
      }
      if (typeof targetMessageId !== "string") {
        if (cleanup) cleanup();
        throw new TypeError("targetMessageId must be a string");
      }
      if (typeof temporary !== "boolean") {
        if (cleanup) cleanup();
        throw new TypeError("temporary must be a boolean");
      }
      if (!Number.isInteger(tool) || tool < ToolKind.None || tool > ToolKind.DeepResearch) {
        if (cleanup) cleanup();
        throw new TypeError("Expected a valid ToolKind");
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
          targetMessageId
        );
      } catch (err) {
        throw failure ? failure.error : translateNativeError(err);
      } finally {
        if (cleanup) cleanup();
      }
    };

    this.chats = {
      sendStream: async (prompt, onEvent, options = {}) =>
        send(prompt, onEvent, options, streamToken(options)),
      stream: async function* (prompt, options = {}) {
        const tokenInfo = streamToken(options);
        const { token } = tokenInfo;
        let queue = [];
        let wake;
        let done = false;
        let failure;
        const notify = () => {
          wake?.();
          wake = undefined;
        };
        const run = send(prompt, (event) => {
          queue.push(event);
          notify();
        }, options, tokenInfo).catch((error) => {
          failure = error;
        }).finally(() => {
          done = true;
          notify();
        });

        try {
          while (!done || queue.length) {
            if (!queue.length) {
              await new Promise((resolve) => { wake = resolve; });
            }
            const batch = queue;
            queue = [];
            for (const event of batch) yield event;
          }
          if (failure) throw failure;
        } finally {
          if (!done) token.cancel();
          await run;
        }
      },
      listPage: (cursor = "", limit = 50) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_LIST_PAGE, cursor, "", limit, false)
        ),
      get: (chatId) =>
        wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.CHATS_GET, chatId, "", 0, false)),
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
            chatId || "",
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
      get: (projectId) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.PROJECTS_GET, projectId, "", 0, false)
        ),
      create: (name, instructions = "") =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.PROJECTS_CREATE,
            name,
            instructions || "",
            0,
            false
          )
        ),
      update: (projectId, name = "", instructions = "") =>
        wrapAsync(
          native.clientAsyncCall(
            this._handle,
            ASYNC_OP.PROJECTS_UPDATE,
            projectId,
            name || "",
            0,
            false,
            instructions || ""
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
            mimeType || "application/octet-stream",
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
    };

    this.research = {
      cancel: (sessionId) =>
        wrapAsync(
          native.clientAsyncCall(this._handle, ASYNC_OP.RESEARCH_CANCEL, sessionId, "", 0, false)
        ),
    };
  }

  open() {
    return wrapAsync(native.clientAsyncCall(this._handle, ASYNC_OP.OPEN, "", "", 0, false));
  }

  close() {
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
  constructor(client, account) {
    super();
    this.client = client;
    this.account = account;

    const self = this;

    const collectStream = async (prompt, options = {}) => {
      const events = [];
      this.emit("send", { prompt, options });
      try {
        const timing = await this.client.chats.sendStream(
          prompt,
          (ev) => {
            events.push(ev);
            this.emit("event", ev);
          },
          options
        );
        return Response.fromEvents(events, timing, StreamEventKind);
      } catch (err) {
        if (this.listenerCount("error") > 0) this.emit("error", err);
        throw err;
      }
    };

    this.chats = {
      send: (prompt, options = {}) => collectStream(prompt, options),
      stream: async function* (prompt, options = {}) {
        self.emit("send", { prompt, options });
        try {
          for await (const ev of self.client.chats.stream(prompt, options)) {
            self.emit("event", ev);
            yield ev;
          }
        } catch (err) {
          if (self.listenerCount("error") > 0) self.emit("error", err);
          throw err;
        }
      },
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
      get: async (chatId) => Chat.fromJson(this, await this.client.chats.get(chatId)),
      list: async ({ cursor = "", limit = 50 } = {}) => {
        const raw = await this.client.chats.listPage(cursor, limit);
        const parsed = safeParseJson(raw, {});
        const arr = Array.isArray(parsed)
          ? parsed
          : Array.isArray(parsed?.items)
            ? parsed.items
            : Array.isArray(parsed?.conversations)
              ? parsed.conversations
              : [];
        const items = arr.map((entry) => Chat.fromJson(this, entry)).filter((c) => c.id);
        return {
          items,
          nextCursor: parsed?.cursor || parsed?.next_cursor || null,
          raw: parsed,
        };
      },
      rename: (chatId, title) => this.client.chats.rename(chatId, title),
      delete: (chatId) => this.client.chats.delete(chatId),
      branch: async (chatId, messageId) =>
        Chat.fromJson(this, await this.client.chats.branch(chatId, messageId)),
      moveToProject: (chatId, projectId = null) =>
        this.client.chats.moveToProject(chatId, projectId || ""),
      download: (chatId, resourceUri) => this.client.chats.downloadResource(chatId, resourceUri),
    };

    this.models = {
      catalog: async (forceRefresh = false) =>
        ModelCatalog.fromJson(await this.client.models.list(forceRefresh)),
      list: async (forceRefresh = false) => {
        const cat = ModelCatalog.fromJson(await this.client.models.list(forceRefresh));
        return cat.models;
      },
      find: async (query = "", forceRefresh = false) => {
        const cat = ModelCatalog.fromJson(await this.client.models.list(forceRefresh));
        return cat.find(query);
      },
    };

    this.projects = {
      list: async ({ cursor = "", limit = 50 } = {}) => {
        const raw = await this.client.projects.listPage(cursor, limit);
        const parsed = safeParseJson(raw, {});
        const arr = Array.isArray(parsed)
          ? parsed
          : Array.isArray(parsed?.items)
            ? parsed.items
            : Array.isArray(parsed?.workspaces)
              ? parsed.workspaces
              : Array.isArray(parsed?.projects)
                ? parsed.projects
                : [];
        const items = arr.map((entry) => Project.fromJson(this, entry)).filter((p) => p.id);
        return {
          items,
          nextCursor: parsed?.cursor || parsed?.next_cursor || null,
          raw: parsed,
        };
      },
      get: async (projectId) => Project.fromJson(this, await this.client.projects.get(projectId)),
      create: async (name, instructions = "") =>
        Project.fromJson(this, await this.client.projects.create(name, instructions)),
      update: async (projectId, { name = "", instructions = "" } = {}) =>
        Project.fromJson(this, await this.client.projects.update(projectId, name, instructions)),
      delete: (projectId) => this.client.projects.delete(projectId),
      listAttachments: async (projectId) =>
        parseAttachmentList(await this.client.projects.listAttachments(projectId)),
      uploadAttachment: async (projectId, filename, data, mimeType = "application/octet-stream") =>
        parseAttachment(
          await this.client.projects.uploadAttachment(projectId, filename, data, mimeType)
        ),
      deleteAttachment: (projectId, attachmentId) =>
        this.client.projects.deleteAttachment(projectId, attachmentId),
    };

    this.audio = {
      limits: async () => parseAudioLimits(await this.client.audio.limits()),
    };

    this.research = {
      cancel: (sessionId) => this.client.research.cancel(sessionId),
    };
  }

  static create(provider, cookies, options = {}) {
    const rt = options.runtime || Runtime.shared();
    const account =
      cookies instanceof Account
        ? cookies
        : new Account(rt, provider, cookies, options.accountOptions);
    const client = new Client(rt, account, options);
    return new WebAIProvider(client, account);
  }

  static async open(provider, cookies, options = {}) {
    const instance = WebAIProvider.create(provider, cookies, options);
    await instance.open();
    return instance;
  }

  async open() {
    await this.client.open();
    this.emit("open", { provider: this.provider() });
  }

  async close() {
    await this.client.close();
    this.emit("close", { provider: this.provider() });
  }

  lifecycleState() {
    return this.client.lifecycleState();
  }

  provider() {
    return this.client.provider();
  }

  hasCapability(cap) {
    return this.client.hasCapability(cap);
  }

  async [Symbol.asyncDispose]() {
    if (this.lifecycleState() === LifecycleState.Open) {
      await this.close();
    }
  }
}

const abiVersion = () => native.abiVersion();
const versionString = () => native.versionString();
const cookiePolicyInfo = wrapSync((p) => native.cookiePolicyInfo(p));
const cookiePolicyValidate = wrapSync((p, c) => native.cookiePolicyValidate(p, c));
const parseRetryAfterMs = wrapSync((v, now) =>
  now === undefined ? native.parseRetryAfterMs(v) : native.parseRetryAfterMs(v, now)
);
const asBuffer = (bytes) => Buffer.isBuffer(bytes) ? bytes : Buffer.from(bytes);
const lz4Compress = wrapSync((bytes) => native.lz4Compress(asBuffer(bytes)));
const lz4Decompress = wrapSync((bytes, max) => native.lz4Decompress(asBuffer(bytes), max));
const sentinelFnv1aUtf8 = wrapSync((s) => native.sentinelFnv1aUtf8(s));

module.exports = {
  ProviderType,
  Capability,
  LifecycleState,
  OperationState,
  StreamEventKind,
  ToolKind,
  MessageAction,
  Runtime,
  CancelToken,
  Account,
  Client,
  WebAIProvider,
  Chat,
  Project,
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
  ...require("./errors"),
};
