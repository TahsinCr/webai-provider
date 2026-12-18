import type { StreamEvent, TimingSnapshot, ChatSendOptions } from "./index";

export interface ModelInfo {
  readonly id: string;
  readonly title: string;
  readonly raw: Record<string, unknown>;
}

export class ModelCatalog {
  readonly models: ModelInfo[];
  readonly defaultModel: string | null;
  readonly raw: unknown;
  find(query?: string): ModelInfo | null;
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

export class Message {
  readonly role: "user" | "assistant";
  readonly channel: string | null;
  readonly attachments: AttachmentInfo[];
  readonly raw: unknown;
  private constructor();
  readonly chat: Chat;
  readonly text: string;
  readonly id: string | null;
  readonly response: Response | null;
  readonly sources: unknown[];
  readonly artifacts: StreamEvent[];
  edit(text: string, options?: ChatSendOptions): MessageOperation;
  retry(options?: ChatSendOptions): MessageOperation;
}

export interface OperationContext {
  readonly name: "chat.send";
  readonly resourceId: string;
  prompt: string;
  model?: string;
  effort?: string;
  readonly metadata: Record<string, unknown>;
}

export interface OperationHook {
  before?(message: Message, context: OperationContext): void | OperationContext | Promise<void | OperationContext>;
  onEvent?(event: StreamEvent, context: OperationContext): void | Promise<void>;
  onSuccess?(response: Response, context: OperationContext): void | Promise<void>;
  onCancelled?(error: unknown, context: OperationContext): void | Promise<void>;
  onError?(error: unknown, context: OperationContext): void | Promise<void>;
  onFinally?(state: number, context: OperationContext): void | Promise<void>;
}

export class MessageOperation implements AsyncIterable<StreamEvent> {
  private constructor();
  readonly message: Message;
  readonly state: number;
  readonly done: boolean;
  readonly context: OperationContext;
  addHook(hook: OperationHook): this;
  readonly hookErrors: unknown[];
  readonly response: Response | null;
  start(): Promise<Response>;
  wait(): Promise<Response>;
  waitFor(kind: number, options?: { after?: number; timeoutMs?: number; signal?: AbortSignal }): Promise<StreamEvent | null>;
  stream(options?: { signal?: AbortSignal }): AsyncIterableIterator<StreamEvent>;
  cancel(): void;
  [Symbol.asyncIterator](): AsyncIterableIterator<StreamEvent>;
  [Symbol.asyncDispose](): Promise<void>;
}

export interface ResponsesCollection {
  create(text: string, options?: ChatSendOptions): MessageOperation;
  list(options?: Pick<QueryOptions<Response>, "predicate" | "limit">): Response[];
  get(id: string): Response | null;
  first(predicate?: (response: Response) => boolean): Response | null;
  last(predicate?: (response: Response) => boolean): Response | null;
  single(predicate?: (response: Response) => boolean): Response | null;
  search(query: string, options?: MatchOptions & Pick<QueryOptions<Response>, "predicate" | "limit">): Response[];
  find(query: string, options?: FindOptions & Pick<QueryOptions<Response>, "predicate">): Response | null;
  clear(): void;
  history(): Promise<Message[]>;
  delete(message: Message): boolean;
  edit(target: Message | Response | string, text: string, options?: ChatSendOptions): MessageOperation;
  retry(target: Message | Response | string, options?: ChatSendOptions): MessageOperation;
}

export interface FileReference {
  readonly url: string;
  readonly name: string;
  readonly messageId: string | null;
  readonly mediaType: string | null;
  readonly sizeBytes: number | null;
}

export class Artifact {
  constructor(entry: { id?: string; name?: string; kind?: string; mimeType?: string; content?: string | Uint8Array; title?: string; width?: number; height?: number; downloadUrl?: string });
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

export class Response {
  readonly parts: ResponsePart[];
  readonly research: ResearchSession | null;
  readonly fileReferences: FileReference[];
  readonly artifactDetails: Artifact[];
  readonly sourceDetails: Array<{ url: string; title: string; snippet: string; fileId: string | null; cited: boolean | null }>;
  retry(options?: ChatSendOptions): MessageOperation;
  branch(): Promise<Chat>;
  readonly messageId?: string;
  readonly userMessageId?: string;
  static fromEvents(events: StreamEvent[], timing: TimingSnapshot | null, kinds?: typeof import("./index").StreamEventKind): Response;
  readonly text: string;
  readonly thinking: string;
  readonly chatId: string | null;
  readonly chat: Chat | null;
  readonly sources: unknown[];
  readonly artifacts: StreamEvent[];
  readonly toolEvents: StreamEvent[];
  readonly timing: TimingSnapshot | null;
  readonly events: StreamEvent[];
}

export interface ChatPage {
  readonly items: Chat[];
  readonly nextCursor: string | null;
  readonly raw: unknown;
}

export interface ProjectPage {
  readonly items: Project[];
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

export class Chat {
  addHook(hook: OperationHook): () => boolean;
  readonly messages: Message[];
  refresh(): Promise<this>;
  readonly responses: ResponsesCollection;
  ask(text: string, options?: Omit<ChatSendOptions, "chatId">): MessageOperation;
  message(id: string, text?: string): Message;
  readonly id: string;
  title: string;
  projectId: string | null;
  readonly raw: unknown;
  send(prompt: string, options?: Omit<ChatSendOptions, "chatId">): Promise<Response>;
  stream(prompt: string, options?: Omit<ChatSendOptions, "chatId">): AsyncIterable<StreamEvent>;
  edit(messageId: string, newPrompt: string, options?: Omit<ChatSendOptions, "chatId">): Promise<Response>;
  retry(messageId: string, options?: Omit<ChatSendOptions, "chatId">): Promise<Response>;
  rename(title: string): Promise<void>;
  delete(): Promise<void>;
  branch(messageId: string): Promise<Chat>;
  moveToProject(projectId?: string | null): Promise<void>;
  download(resourceUri: string): Promise<DownloadedResource>;
}

export class Project {
  readonly resources: AttachmentInfo[];
  refresh(): Promise<this>;
  readonly chats: ResourceCollection<Chat, ChatPage>;
  ask(text: string, options?: Omit<ChatSendOptions, "projectId">): MessageOperation;
  rename(name: string): Promise<Project>;
  setInstructions(instructions: string): Promise<Project>;
  readonly id: string;
  name: string;
  instructions: string;
  raw: unknown;
  readonly attachments: {
    list(): Promise<AttachmentInfo[]>;
    upload(filename: string, data: Buffer | Uint8Array | string, mimeType?: string): Promise<AttachmentInfo>;
    delete(attachmentId: string): Promise<void>;
  };
  listChats(options?: { cursor?: string; limit?: number }): Promise<ChatPage>;
  update(patch?: { name?: string; instructions?: string }): Promise<Project>;
  delete(): Promise<void>;
}
