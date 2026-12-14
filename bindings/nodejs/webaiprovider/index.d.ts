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
}

export class Client {
  constructor(
    runtime: Runtime,
    account: Account,
    options?: {
      originOverride?: string;
      allowPrivateIps?: boolean;
      verifyTls?: boolean;
      connectTimeoutMs?: number;
      readTimeoutMs?: number;
      proxyUrl?: string;
    }
  );
  open(): Promise<void>;
  close(): Promise<void>;
  lifecycleState(): number;
  provider(): string;
  hasCapability(cap: number): boolean;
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
  };
  readonly models: {
    list(forceRefresh?: boolean): Promise<string>;
  };
  readonly projects: {
    listPage(cursor?: string, limit?: number): Promise<string>;
  };
  readonly audio: {
    limits(): Promise<string>;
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
