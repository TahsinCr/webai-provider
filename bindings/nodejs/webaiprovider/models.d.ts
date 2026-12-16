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

export class Response {
  readonly text: string;
  readonly thinking: string;
  readonly chatId: string | null;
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
