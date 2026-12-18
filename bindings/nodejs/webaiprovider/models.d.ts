import type { StreamEvent, TimingSnapshot, ChatSendOptions } from "./index";
import type { GenericSpec, ProviderSpec } from "./providers/base";

export interface ModelInfo {
  readonly id: string;
  readonly title: string;
  readonly raw: Record<string, unknown>;
}

export interface ResolvedModelSelection {
  readonly modelId: string;
  readonly modelTitle: string;
  readonly effortId: string;
  readonly effortTitle: string;
  readonly fromCatalog: boolean;
}

export class ModelCatalog {
  readonly models: ModelInfo[];
  readonly defaultModel: string | null;
  readonly raw: unknown;
  find(query?: string): ModelInfo | null;
  search(query?: string, options?: FindOptions): ModelInfo[];
  resolve(
    modelId?: string,
    effortId?: string,
    staticFallback?: unknown[]
  ): ResolvedModelSelection;
}

export interface QueryOptions<T> {
  cursor?: string;
  limit?: number;
  pageSize?: number;
  predicate?: (item: T) => boolean;
}

export interface MatchOptions {
  exact?: boolean;
  startsWith?: boolean;
  endsWith?: boolean;
}

export interface FindOptions extends MatchOptions {
  last?: boolean;
  single?: boolean;
}

export interface ResourceCollection<T, Page> {
  list(options?: { cursor?: string; limit?: number }): Promise<Page>;
  iterate(options?: QueryOptions<T>): AsyncIterableIterator<T>;
  all(options?: QueryOptions<T>): Promise<T[]>;
  first(options?: QueryOptions<T>): Promise<T | null>;
  last(options?: QueryOptions<T>): Promise<T | null>;
  single(options?: Omit<QueryOptions<T>, "limit">): Promise<T | null>;
  find(query: string, options?: QueryOptions<T> & FindOptions): Promise<T | null>;
  search(query: string, options?: QueryOptions<T> & MatchOptions): Promise<T[]>;
}

export class Message<P extends ProviderSpec = GenericSpec> {
  readonly role: "user" | "assistant";
  readonly channel: string | null;
  readonly attachments: AttachmentInfo[];
  readonly raw: unknown;
  private constructor();
  readonly chat: Chat<P>;
  readonly text: string;
  readonly id: string | null;
  readonly response: Response<P> | null;
  readonly sources: unknown[];
  readonly artifacts: StreamEvent[];
  edit(text: string, options?: ChatSendOptions<P>): MessageOperation<P>;
  retry(options?: ChatSendOptions<P>): MessageOperation<P>;
}

export interface OperationContext {
  readonly name: "chat.send";
  readonly resourceId: string;
  prompt: string;
  model?: string;
  effort?: string;
  readonly metadata: Record<string, unknown>;
}

export interface OperationHook<P extends ProviderSpec = GenericSpec> {
  before?(
    message: Message<P>,
    context: OperationContext
  ): void | OperationContext | Promise<void | OperationContext>;
  onEvent?(event: StreamEvent, context: OperationContext): void | Promise<void>;
  onSuccess?(response: Response<P>, context: OperationContext): void | Promise<void>;
  onCancelled?(error: unknown, context: OperationContext): void | Promise<void>;
  onError?(error: unknown, context: OperationContext): void | Promise<void>;
  onFinally?(state: number, context: OperationContext): void | Promise<void>;
}

export class MessageOperation<P extends ProviderSpec = GenericSpec>
  implements AsyncIterable<StreamEvent>
{
  private constructor();
  readonly message: Message<P>;
  readonly state: number;
  readonly done: boolean;
  readonly context: OperationContext;
  addHook(hook: OperationHook<P>): this;
  readonly hookErrors: unknown[];
  readonly response: Response<P> | null;
  start(): Promise<Response<P>>;
  wait(): Promise<Response<P>>;
  waitFor(
    kind: number,
    options?: { after?: number; timeoutMs?: number; signal?: AbortSignal }
  ): Promise<StreamEvent | null>;
  stream(options?: { signal?: AbortSignal }): AsyncIterableIterator<StreamEvent>;
  cancel(): void;
  [Symbol.asyncIterator](): AsyncIterableIterator<StreamEvent>;
  [Symbol.asyncDispose](): Promise<void>;
}

export interface ResponsesCollection<P extends ProviderSpec = GenericSpec> {
  create(text: string, options?: ChatSendOptions<P>): MessageOperation<P>;
  list(options?: Pick<QueryOptions<Response<P>>, "predicate" | "limit">): Response<P>[];
  get(id: string): Response<P> | null;
  first(predicate?: (response: Response<P>) => boolean): Response<P> | null;
  last(predicate?: (response: Response<P>) => boolean): Response<P> | null;
  single(predicate?: (response: Response<P>) => boolean): Response<P> | null;
  search(
    query: string,
    options?: MatchOptions & Pick<QueryOptions<Response<P>>, "predicate" | "limit">
  ): Response<P>[];
  find(
    query: string,
    options?: FindOptions & Pick<QueryOptions<Response<P>>, "predicate">
  ): Response<P> | null;
  clear(): void;
  history(): Promise<Message<P>[]>;
  delete(message: Message<P>): boolean;
  edit(
    target: Message<P> | Response<P> | string,
    text: string,
    options?: ChatSendOptions<P>
  ): MessageOperation<P>;
  retry(
    target: Message<P> | Response<P> | string,
    options?: ChatSendOptions<P>
  ): MessageOperation<P>;
}

export interface FileReference {
  readonly url: string;
  readonly name: string;
  readonly messageId: string | null;
  readonly mediaType: string | null;
  readonly sizeBytes: number | null;
}

export class Artifact {
  constructor(entry?: {
    id?: string;
    name?: string;
    kind?: string;
    mimeType?: string;
    content?: string | Uint8Array;
    title?: string;
    width?: number;
    height?: number;
    downloadUrl?: string;
  });
  readonly id: string;
  readonly name: string;
  readonly kind: string;
  readonly mimeType: string;
  readonly title: string;
  readonly width: number | null;
  readonly height: number | null;
  readonly downloadUrl: string | null;
  readonly content: string | Uint8Array | null;
  readBytes(): Buffer;
  readText(encoding?: BufferEncoding): string;
  save(path: string): Promise<string>;
}

export type ResponsePart =
  | { readonly type: "text" | "thinking"; readonly id: string; readonly text: string }
  | { readonly type: "tool"; readonly id: string; readonly event: StreamEvent };

export class Response<P extends ProviderSpec = GenericSpec> {
  readonly parts: ResponsePart[];
  readonly research: ResearchSession | null;
  readonly fileReferences: FileReference[];
  readonly artifactDetails: Artifact[];
  readonly sourceDetails: Array<{
    url: string;
    title: string;
    snippet: string;
    fileId: string | null;
    cited: boolean | null;
  }>;
  retry(options?: ChatSendOptions<P>): MessageOperation<P>;
  branch: P["supportsBranch"] extends true ? () => Promise<Chat<P>> : never;
  readonly messageId?: string;
  readonly userMessageId?: string;
  static fromEvents<SP extends ProviderSpec = GenericSpec>(
    events: StreamEvent[],
    timing: TimingSnapshot | null,
    kinds?: typeof import("./index").StreamEventKind
  ): Response<SP>;
  readonly text: string;
  readonly thinking: string;
  readonly chatId: string | null;
  readonly chat: Chat<P> | null;
  readonly sources: unknown[];
  readonly artifacts: StreamEvent[];
  readonly toolEvents: StreamEvent[];
  readonly timing: TimingSnapshot | null;
  readonly events: StreamEvent[];
}

export interface ChatPage<P extends ProviderSpec = GenericSpec> {
  readonly items: Chat<P>[];
  readonly nextCursor: string | null;
  readonly raw: unknown;
}

export interface ProjectPage<P extends ProviderSpec = GenericSpec> {
  readonly items: Project<P>[];
  readonly nextCursor: string | null;
  readonly raw: unknown;
}

export interface AttachmentInfo {
  readonly id: string;
  readonly name: string;
  readonly mimeType: string;
  readonly raw: Record<string, unknown>;
}

export interface DownloadedResource {
  readonly bytes: Buffer;
  readonly mimeType: string;
}

export interface AudioInfo {
  readonly format: string;
  readonly sample_rate_hz: number;
  readonly channels: number;
  readonly bits_per_sample: number;
  readonly duration_ms: number;
  readonly byte_length: number;
  readonly [key: string]: unknown;
}

export interface TranscriptionResult {
  readonly text: string;
  readonly language: string;
  readonly durationMs: number;
  readonly raw: Record<string, unknown>;
}

export interface ResearchSession {
  readonly sessionId: string;
  readonly chatId: string;
  readonly status: unknown;
  readonly plan: unknown;
  readonly progress: unknown;
  readonly report: unknown;
  readonly raw: Record<string, unknown>;
}

export interface AudioLimits {
  readonly provider: string;
  readonly defaultSampleRate: number;
  readonly defaultChannels: number;
  readonly supportsLiveStream: boolean;
  readonly supportedFormats: string[];
  readonly raw: unknown;
}

export class Chat<P extends ProviderSpec = GenericSpec> {
  addHook(hook: OperationHook<P>): () => boolean;
  readonly messages: Message<P>[];
  refresh(): Promise<this>;
  readonly responses: ResponsesCollection<P>;
  ask(text: string, options?: Omit<ChatSendOptions<P>, "chatId">): MessageOperation<P>;
  message(id: string, text?: string): Message<P>;
  readonly id: string;
  title: string;
  projectId: string | null;
  readonly raw: unknown;
  send(prompt: string, options?: Omit<ChatSendOptions<P>, "chatId">): Promise<Response<P>>;
  stream(prompt: string, options?: Omit<ChatSendOptions<P>, "chatId">): AsyncIterable<StreamEvent>;
  edit(
    messageId: string,
    newPrompt: string,
    options?: Omit<ChatSendOptions<P>, "chatId">
  ): Promise<Response<P>>;
  retry(messageId: string, options?: Omit<ChatSendOptions<P>, "chatId">): Promise<Response<P>>;
  rename(title: string): Promise<void>;
  delete(): Promise<void>;
  branch: P["supportsBranch"] extends true ? (messageId: string) => Promise<Chat<P>> : never;
  moveToProject: P["supportsMoveToProject"] extends true
    ? (projectId?: string | null) => Promise<void>
    : never;
  download(resourceUri: string): Promise<DownloadedResource>;
}

export class Project<P extends ProviderSpec = GenericSpec> {
  readonly resources: AttachmentInfo[];
  refresh(): Promise<this>;
  readonly chats: ResourceCollection<Chat<P>, ChatPage<P>>;
  ask(text: string, options?: Omit<ChatSendOptions<P>, "projectId">): MessageOperation<P>;
  rename(name: string): Promise<Project<P>>;
  setInstructions(instructions: string): Promise<Project<P>>;
  readonly id: string;
  name: string;
  instructions: string;
  raw: unknown;
  readonly attachments: {
    list(): Promise<AttachmentInfo[]>;
    upload(
      filename: string,
      data: Buffer | Uint8Array | string,
      mimeType?: string
    ): Promise<AttachmentInfo>;
    delete(attachmentId: string): Promise<void>;
  };
  listChats(options?: { cursor?: string; limit?: number }): Promise<ChatPage<P>>;
  update(patch?: { name?: string; instructions?: string }): Promise<Project<P>>;
  delete(): Promise<void>;
}
