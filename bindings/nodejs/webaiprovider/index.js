"use strict";

const path = require("node:path");
const { existsSync } = require("node:fs");
const { translateNativeError } = require("./errors");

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

class Runtime {
  constructor(workerThreads = 0) {
    this._handle = wrapSync(() => native.runtimeCreate(workerThreads))();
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
      if (options.cancelToken == null) return new CancelToken();
      if (!(options.cancelToken instanceof CancelToken)) {
        throw new TypeError("cancelToken must be a CancelToken");
      }
      return options.cancelToken.child();
    };
    const send = async (prompt, onEvent, options, token) => {
      if (typeof prompt !== "string" || typeof onEvent !== "function") {
        throw new TypeError("Expected a prompt string and an event callback");
      }
      const chatId = options.chatId ?? "";
      const model = options.model ?? "";
      const effort = options.effort ?? "";
      const tool = options.tool ?? ToolKind.None;
      const temporary = options.temporary ?? false;
      if (typeof chatId !== "string" || typeof model !== "string" || typeof effort !== "string") {
        throw new TypeError("chatId, model and effort must be strings");
      }
      if (typeof temporary !== "boolean") throw new TypeError("temporary must be a boolean");
      if (!Number.isInteger(tool) || tool < ToolKind.None || tool > ToolKind.DeepResearch) {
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
          this._handle, prompt, dispatch, chatId, model, effort, tool, temporary, token._handle
        );
      } catch (err) {
        throw failure ? failure.error : translateNativeError(err);
      }
    };

    this.chats = {
      sendStream: async (prompt, onEvent, options = {}) =>
        send(prompt, onEvent, options, streamToken(options)),
      stream: async function* (prompt, options = {}) {
        const token = streamToken(options);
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
        }, options, token).catch((error) => {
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
  Runtime,
  CancelToken,
  Account,
  Client,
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
