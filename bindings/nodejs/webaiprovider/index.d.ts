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
  Response,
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

export class Account {
  constructor(
    runtime: Runtime,
    provider: string | number,
    cookies: Record<string, string>,
    options?: { id?: string; name?: string; isActive?: boolean }
  );
  readonly id: string;
  readonly provider: string;
  sessionFingerprint(): string;
}

export interface ChatSendOptions {
  chatId?: string;
  model?: string;
  effort?: string;
  tool?: number;
  temporary?: boolean;
  cancelToken?: CancelToken;
  signal?: AbortSignal;
  action?: number;
  targetMessageId?: string;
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
  };
  readonly research: {
    cancel(sessionId: string): Promise<void>;
  };
}

export class WebAIProvider extends EventEmitter {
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
  open(): Promise<void>;
  close(): Promise<void>;
  lifecycleState(): number;
  provider(): string;
  hasCapability(cap: number): boolean;
  [Symbol.asyncDispose](): Promise<void>;
  readonly chats: {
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
  readonly projects: {
    list(options?: { cursor?: string; limit?: number }): Promise<ProjectPage>;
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
  };
  readonly research: {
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
