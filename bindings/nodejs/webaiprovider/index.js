"use strict";

const path = require("node:path");
const { translateNativeError, ...errors } = require("./errors");

const native = require(
  path.resolve(__dirname, "..", "..", "..", "build", "Release", "webaiprovider_native.node")
);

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
    return wrapSync(() => native.accountInfo(this._handle).fingerprint)();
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
    const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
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
    const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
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
        options.readTimeoutMs ?? 0
      )
    )();

    this.chats = {
      sendStream: async (prompt, onEvent, sendOpts = {}) => {
        let cbErr = null;
        const wrappedCb = (ev) => {
          try {
            return onEvent(ev);
          } catch (err) {
            cbErr = err;
            return false;
          }
        };
        try {
          const result = await wrapAsync(
            native.clientSendStream(
              this._handle,
              prompt,
              wrappedCb,
              sendOpts.chatId ?? "",
              sendOpts.model ?? "",
              sendOpts.effort ?? "",
              sendOpts.tool ?? ToolKind.None,
              sendOpts.temporary ?? false,
              sendOpts.cancelToken ? sendOpts.cancelToken._handle : null
            )
          );
          if (cbErr) throw cbErr;
          return result;
        } catch (err) {
          if (cbErr) throw cbErr;
          throw err;
        }
      },
      stream: async function* (prompt, sendOpts = {}) {
        const queue = [];
        let done = false;
        let streamErr = null;
        let wake = null;

        const notify = () => {
          if (wake) {
            const w = wake;
            wake = null;
            w();
          }
        };

        const runPromise = this.sendStream(
          prompt,
          (ev) => {
            queue.push(ev);
            notify();
            return true;
          },
          sendOpts
        ).then(
          () => {
            done = true;
            notify();
          },
          (err) => {
            streamErr = err;
            done = true;
            notify();
          }
        );

        while (!done || queue.length > 0) {
          if (queue.length > 0) {
            yield queue.shift();
          } else {
            await new Promise((resolve) => {
              wake = resolve;
            });
          }
        }
        await runPromise;
        if (streamErr) throw streamErr;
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
  abiVersion: () => native.abiVersion(),
  versionString: () => native.versionString(),
  cookiePolicyInfo: wrapSync((p) => native.cookiePolicyInfo(p)),
  cookiePolicyValidate: wrapSync((p, c) => native.cookiePolicyValidate(p, c)),
  parseRetryAfterMs: wrapSync((v, now) =>
    now === undefined ? native.parseRetryAfterMs(v) : native.parseRetryAfterMs(v, now)
  ),
  lz4Compress: wrapSync((b) =>
    native.lz4Compress(Buffer.isBuffer(b) ? b : Buffer.from(b))
  ),
  lz4Decompress: wrapSync((b, max) =>
    native.lz4Decompress(Buffer.isBuffer(b) ? b : Buffer.from(b), max)
  ),
  sentinelFnv1aUtf8: wrapSync((s) => native.sentinelFnv1aUtf8(s)),
  ...errors,
};
