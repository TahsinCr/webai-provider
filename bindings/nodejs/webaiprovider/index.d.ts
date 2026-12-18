import type { CredentialStore } from "./store";
import type { EventEmitter } from "node:events";
import type {
  AttachmentInfo,
  AudioLimits,
  Chat,
  ChatPage,
  DownloadedResource,
  ModelCatalog,
  ModelInfo,
  Project,
  ProjectPage,
  ResearchSession,
  Response,
  TranscriptionResult,
} from "./models";

export const ProviderType: {
  readonly Unknown: number;
  readonly ChatGPT: number;
  readonly Claude: number;
  readonly Gemini: number;
  readonly Grok: number;
};

export const Capability: {
  readonly Chat: number;
  readonly Temporary: number;
  readonly History: number;
  readonly Rename: number;
  readonly Delete: number;
  readonly Auth: number;
  readonly Attachments: number;
  readonly Resources: number;
  readonly Projects: number;
  readonly ProjectCreate: number;
  readonly ProjectUpdate: number;
  readonly ProjectDelete: number;
  readonly ProjectMembership: number;
  readonly Models: number;
  readonly Effort: number;
  readonly MessageEdit: number;
  readonly MessageRetry: number;
  readonly ChatBranch: number;
  readonly WebSearch: number;
  readonly ImageGeneration: number;
  readonly DeepResearch: number;
  readonly Transcribe: number;
};

export const LifecycleState: {
  readonly Created: number;
  readonly Opening: number;
  readonly Open: number;
  readonly OpenFailed: number;
  readonly Closing: number;
  readonly Closed: number;
  readonly CloseFailed: number;
};

export const OperationState: {
  readonly Pending: number;
  readonly Preparing: number;
  readonly Sending: number;
  readonly Streaming: number;
  readonly Completed: number;
  readonly Failed: number;
  readonly Cancelled: number;
};

export const StreamEventKind: {
  readonly ThinkingBegin: number;
  readonly ThinkingDelta: number;
  readonly ThinkingReplace: number;
  readonly ThinkingEnd: number;
  readonly OutputBegin: number;
  readonly OutputDelta: number;
  readonly OutputReplace: number;
  readonly OutputEnd: number;
  readonly GenerationEnd: number;
  readonly VerificationBegin: number;
  readonly ResponsePartsResolved: number;
  readonly SourceDiscovered: number;
  readonly ArtifactDiscovered: number;
  readonly ResearchPlanReady: number;
  readonly ResearchProgress: number;
  readonly ToolEvent: number;
  readonly StatusTerminal: number;
};

export const ToolKind: {
  readonly None: number;
  readonly WebSearch: number;
  readonly ImageGeneration: number;
  readonly DeepResearch: number;
};

export const MessageAction: {
  readonly Send: number;
  readonly Edit: number;
  readonly Retry: number;
};

export const AudioFormat: {
  readonly Unknown: number;
  readonly Pcm16: number;
  readonly Wav: number;
  readonly Opus: number;
  readonly WebmOpus: number;
  readonly OggVorbis: number;
  readonly Mp4Aac: number;
};

export const TranscriptionEventKind: {
  readonly SessionStarted: number;
  readonly SpeechStarted: number;
  readonly SpeechStopped: number;
  readonly Partial: number;
  readonly Final: number;
  readonly Done: number;
  readonly Warning: number;
  readonly Error: number;
};

export const ResearchStatus: {
  readonly Planning: number;
  readonly WaitingForApproval: number;
  readonly Running: number;
  readonly Paused: number;
  readonly Completed: number;
  readonly Cancelled: number;
  readonly Failed: number;
};

export interface StreamEvent {
  kind: number;
  operationState: number;
  partId: string;
  text: string;
  metadataJson: string;
  researchStatus: number;
}

export interface TimingSnapshot {
  dnsMs: number;
  tcpConnectMs: number;
  tlsConnectMs: number;
  readyMs: number;
  firstByteMs: number;
  responseWaitMs: number;
  totalMs: number;
  connectionsReused: number;
  connectionsOpened: number;
}

export interface CookiePolicyInfo {
  provider: number;
  origin: string;
  host: string;
  browserDomain: string;
  requiredCookie: string;
  allowChunks: boolean;
}

export class Runtime {
  constructor(workerThreads?: number);
  static shared(): Runtime;
}

export class CancelToken {
  constructor();
  child(): CancelToken;
  cancel(): void;
  isCancelled(): boolean;
}

export interface AccountFromCookiesOptions {
  runtime?: Runtime;
  id?: string;
  name?: string;
  isActive?: boolean;
}

export interface AccountFromBrowserOptions extends AccountFromCookiesOptions {
  browser?: string;
  profile?: string;
}

export interface AccountFromCdpOptions extends AccountFromCookiesOptions {
  timeoutMs?: number;
}

export interface AccountFromLoginOptions extends AccountFromBrowserOptions {
  timeoutMs?: number;
  headless?: boolean;
}

export class Account {
  constructor(
    runtime: Runtime,
    provider: string | number,
    cookies:
      | Record<string, string>
      | Array<{ name: string; value: string }>
      | Map<string, string>,
    options?: { id?: string; name?: string; isActive?: boolean }
  );
  static fromCookies(
    provider: string | number,
    cookies:
      | Record<string, string>
      | Array<{ name: string; value: string }>
      | Map<string, string>,
    options?: AccountFromCookiesOptions
  ): Account;
  static fromStore(
    storeOrPath: CredentialStore | string,
    provider: string | number,
    id: string,
    options?: AccountFromCookiesOptions
  ): Promise<Account>;
  static defaultBrowser(): Promise<string | null>;
  static listProfiles(browser?: string): Promise<
    Array<{
      family: string;
      browser: string;
      id: string;
      name: string;
      cookiesPath: string;
      keyFilePath: string;
    }>
  >;
  static fromBrowser(
    provider: string | number,
    options?: AccountFromBrowserOptions
  ): Promise<Account>;
  static fromCdp(
    provider: string | number,
    cdpHttpUrl: string,
    options?: AccountFromCdpOptions
  ): Promise<Account>;
  static fromLogin(
    provider: string | number,
    options?: AccountFromLoginOptions
  ): Promise<Account>;
  readonly id: string;
  readonly provider: string;
  sessionFingerprint(): string;
}

export interface AttachmentInput {
  path?: string;
  name?: string;
  filename?: string;
  mimeType?: string;
  data?: Buffer | Uint8Array | string;
}

export interface AudioConfig {
  format?: number | string;
  sampleRateHz?: number;
  channels?: number;
  bitsPerSample?: number;
  languageHint?: string;
}

export interface TranscriptionEvent {
  kind: number;
  text: string;
  utteranceId: string;
  language: string;
  errorMessage: string;
  isFinal: boolean;
}

export interface LiveAudioOptions extends AudioStreamOptions {
  /** Callback mode requires synchronous onEvent and disables iteration. */
  delivery?: "iterator" | "callback";
}

export interface AudioStreamOptions {
  onEvent?: (event: TranscriptionEvent) => void;
  cancelToken?: CancelToken;
  signal?: AbortSignal;
}

export class AudioStream {
  push(chunk: Buffer | Uint8Array | string): Promise<void>;
  finish(): Promise<unknown>;
  cancel(): Promise<void>;
  [Symbol.asyncIterator](): AsyncIterableIterator<TranscriptionEvent>;
  [Symbol.asyncDispose](): Promise<void>;
}

export class SentinelRuntime {
  constructor();
  buildRequirementToken(persona?: string, flow?: string, userAgent?: string): string;
  solveChallenge(
    reqJson: string | Record<string, unknown>,
    userAgent?: string,
    cachedToken?: string
  ): Record<string, unknown>;
  clear(): void;
}

export interface ChatSendOptions {
  chatId?: string;
  model?: string;
  effort?: string;
  tool?: number;
  toolTimeoutMs?: number;
  temporary?: boolean;
  cancelToken?: CancelToken;
  signal?: AbortSignal;
  action?: number;
  targetMessageId?: string;
  projectId?: string;
  attachments?: Array<string | AttachmentInput>;
}

export interface ClientOptions {
  originOverride?: string;
  allowPrivateIps?: boolean;
  verifyTls?: boolean;
  connectTimeoutMs?: number;
  readTimeoutMs?: number;
  proxyUrl?: string;
}

export interface ProviderOptions extends ClientOptions {
  runtime?: Runtime;
  accountOptions?: { id?: string; name?: string; isActive?: boolean };
}

export class Client {
  constructor(runtime: Runtime, account: Account, options?: ClientOptions);
  open(): Promise<void>;
  close(): Promise<void>;
  verifyAccount(): Promise<string>;
  lifecycleState(): number;
  provider(): string;
  hasCapability(cap: number): boolean;
  [Symbol.asyncDispose](): Promise<void>;
  readonly chats: {
    sendStream(
      prompt: string,
      onEvent: (event: StreamEvent) => boolean | void,
      options?: ChatSendOptions
    ): Promise<TimingSnapshot>;
    stream(prompt: string, options?: ChatSendOptions): AsyncIterable<StreamEvent>;
    listPage(cursor?: string, limit?: number): Promise<string>;
    prepare(chatId?: string): Promise<string>;
    get(chatId: string): Promise<string>;
    rename(chatId: string, title: string): Promise<void>;
    delete(chatId: string): Promise<void>;
    branch(chatId: string, messageId: string): Promise<string>;
    moveToProject(chatId: string, projectId?: string): Promise<void>;
    downloadResource(chatId: string, resourceUri: string): Promise<DownloadedResource>;
  };
  readonly models: {
    list(forceRefresh?: boolean): Promise<string>;
  };
  readonly projects: {
    listPage(cursor?: string, limit?: number): Promise<string>;
    listChats(projectId: string, cursor?: string, limit?: number): Promise<string>;
    options(): Promise<string>;
    get(projectId: string): Promise<string>;
    create(name: string, instructions?: string): Promise<string>;
    update(projectId: string, name?: string, instructions?: string): Promise<string>;
    delete(projectId: string): Promise<void>;
    listAttachments(projectId: string): Promise<string>;
    uploadAttachment(
      projectId: string,
      filename: string,
      data: Buffer | Uint8Array | string,
      mimeType?: string
    ): Promise<string>;
    deleteAttachment(projectId: string, attachmentId: string): Promise<void>;
  };
  readonly audio: {
    limits(): Promise<string>;
    openStream(
      config?: AudioConfig,
      onEventOrOptions?: ((event: TranscriptionEvent) => void) | LiveAudioOptions,
      cancelToken?: CancelToken
    ): Promise<AudioStream>;
    transcribe(
      audioBytes: Buffer | Uint8Array | string,
      config?: AudioConfig,
      options?: { cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<string>;
    transcribeStream(
      audioBytes: Buffer | Uint8Array | string,
      config?: AudioConfig,
      onEvent?: (event: TranscriptionEvent) => void,
      options?: { cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<string>;
  };
  readonly research: {
    start(
      prompt: string,
      options?: { chatId?: string; modelId?: string; cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<string>;
    approve(
      sessionId: string,
      options?: { chatId?: string; cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<string>;
    poll(
      sessionId: string,
      options?: { chatId?: string; cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<string>;
    cancel(sessionId: string): Promise<void>;
  };
}

export interface SDKEvent {
  readonly name: string;
  readonly resourceId: string;
  readonly relatedId: string | null;
  readonly stream: StreamEvent | null;
}

export interface SDKEvents {
  subscribe(filter: {
    name?: string;
    resourceId?: string;
    predicate?: (event: SDKEvent) => boolean;
    onError?: (error: unknown) => void;
  }, listener: (event: SDKEvent) => void): () => boolean;
  publish(name: string, resourceId?: string, relatedId?: string | null, stream?: StreamEvent | null): void;
}

export class WebAIProvider extends EventEmitter {
  readonly events: SDKEvents;
  addHook(hook: import("./models").OperationHook): () => boolean;
  readonly client: Client;
  readonly account: Account;
  static create(
    provider: string | number,
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): WebAIProvider;
  static open(
    provider: string | number,
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): Promise<WebAIProvider>;
  static fromBrowser(
    provider: string | number,
    options?: ProviderOptions & AccountFromBrowserOptions & { open?: boolean }
  ): Promise<WebAIProvider>;
  static fromCdp(
    provider: string | number,
    cdpHttpUrl: string,
    options?: ProviderOptions & AccountFromCdpOptions & { open?: boolean }
  ): Promise<WebAIProvider>;
  static fromLogin(
    provider: string | number,
    options?: ProviderOptions & AccountFromLoginOptions & { open?: boolean }
  ): Promise<WebAIProvider>;
  static fromStore(
    storeOrPath: CredentialStore | string,
    provider: string | number,
    id: string,
    options?: ProviderOptions & AccountFromCookiesOptions & { open?: boolean }
  ): Promise<WebAIProvider>;
  open(): Promise<void>;
  close(): Promise<void>;
  verifyAccount(): Promise<Record<string, unknown>>;
  lifecycleState(): number;
  provider(): string;
  hasCapability(cap: number): boolean;
  [Symbol.asyncDispose](): Promise<void>;
  readonly chats: import("./models").ResourceCollection<Chat, ChatPage> & {
    allWithProjects(options?: {
      limit?: number; projectLimit?: number; pageSize?: number; concurrency?: number; signal?: AbortSignal;
    }): Promise<Chat[]>;
    ask(prompt: string, options?: ChatSendOptions): import("./models").MessageOperation;
    send(prompt: string, options?: ChatSendOptions): Promise<Response>;
    stream(prompt: string, options?: ChatSendOptions): AsyncIterable<StreamEvent>;
    edit(
      chatId: string,
      messageId: string,
      newPrompt: string,
      options?: Omit<ChatSendOptions, "chatId">
    ): Promise<Response>;
    retry(
      chatId: string,
      messageId: string,
      options?: Omit<ChatSendOptions, "chatId">
    ): Promise<Response>;
    chat(chatId: string): Chat;
    prepare(chatId?: string): Promise<Chat>;
    get(chatId: string): Promise<Chat>;
    list(options?: { cursor?: string; limit?: number }): Promise<ChatPage>;
    rename(chatId: string, title: string): Promise<void>;
    delete(chatId: string): Promise<void>;
    branch(chatId: string, messageId: string): Promise<Chat>;
    moveToProject(chatId: string, projectId?: string | null): Promise<void>;
    download(chatId: string, resourceUri: string): Promise<DownloadedResource>;
  };
  readonly models: {
    catalog(forceRefresh?: boolean): Promise<ModelCatalog>;
    list(forceRefresh?: boolean): Promise<ModelInfo[]>;
    find(query?: string, forceRefresh?: boolean): Promise<ModelInfo | null>;
  };
  readonly projects: import("./models").ResourceCollection<Project, ProjectPage> & {
    list(options?: { cursor?: string; limit?: number }): Promise<ProjectPage>;
    listChats(projectId: string, options?: { cursor?: string; limit?: number }): Promise<ChatPage>;
    options(): Promise<Record<string, unknown>>;
    get(projectId: string): Promise<Project>;
    create(name: string, instructions?: string): Promise<Project>;
    update(
      projectId: string,
      patch?: { name?: string; instructions?: string }
    ): Promise<Project>;
    delete(projectId: string): Promise<void>;
    listAttachments(projectId: string): Promise<AttachmentInfo[]>;
    uploadAttachment(
      projectId: string,
      filename: string,
      data: Buffer | Uint8Array | string,
      mimeType?: string
    ): Promise<AttachmentInfo>;
    deleteAttachment(projectId: string, attachmentId: string): Promise<void>;
  };
  readonly audio: {
    limits(): Promise<AudioLimits>;
    openStream(
      config?: AudioConfig,
      onEventOrOptions?: ((event: TranscriptionEvent) => void) | LiveAudioOptions
    ): Promise<AudioStream>;
    transcribe(
      audioBytes: Buffer | Uint8Array | string,
      config?: AudioConfig,
      options?: { cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<TranscriptionResult>;
    transcribeStream(
      audioBytes: Buffer | Uint8Array | string,
      config?: AudioConfig,
      options?: AudioStreamOptions
    ): AsyncIterable<TranscriptionEvent>;
  };
  readonly research: {
    wait(session: ResearchSession, options?: {
      timeoutMs?: number; intervalMs?: number; signal?: AbortSignal; cancelToken?: CancelToken;
    }): Promise<ResearchSession>;
    start(
      prompt: string,
      options?: { chatId?: string; modelId?: string; cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<ResearchSession>;
    approve(
      sessionId: string,
      options?: { chatId?: string; cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<ResearchSession>;
    poll(
      sessionId: string,
      options?: { chatId?: string; cancelToken?: CancelToken; signal?: AbortSignal }
    ): Promise<ResearchSession>;
    cancel(sessionId: string): Promise<void>;
  };
}

export class SseDecoder {
  constructor(options?: { maxEventBytes?: number; maxDataLines?: number; strictUtf8?: boolean });
  feed(
    chunk: Buffer | Uint8Array,
    finalChunk?: boolean
  ): Array<{ data: string; event: string; id: string | null; retryMs: number | null }>;
}

export class JspbDecoder {
  constructor(options?: {
    prefix?: string;
    maxFrameUnits?: number;
    lengthIncludesSeparator?: boolean;
  });
  feed(chunk: Buffer | Uint8Array, finalChunk?: boolean): string[];
}

export function abiVersion(): number;
export function versionString(): string;
export function cookiePolicyInfo(provider: string | number): CookiePolicyInfo;
export function cookiePolicyValidate(
  provider: string | number,
  cookies: Record<string, string>
): boolean;
export function parseRetryAfterMs(value: string, nowUnixSec?: number): number | null;
export function lz4Compress(input: Buffer | Uint8Array): Buffer;
export function lz4Decompress(input: Buffer | Uint8Array, maxOutputBytes: number): Buffer;
export function sentinelFnv1aUtf8(input: string): string;

export * from "./errors";
export * from "./models";
export * from "./store";
