export const Models: {
  readonly Auto: "auto";
  readonly Low: "low";
  readonly Medium: "medium";
  readonly High: "high";
};

export type ModelTier = (typeof Models)[keyof typeof Models];

export interface EffortRef<TProvider extends string = string, TModel extends string = string> {
  readonly provider: TProvider;
  readonly modelId: TModel;
  readonly id: string;
  readonly name: string;
  readonly rank: number;
}

export interface ModelSelection {
  readonly model: string;
  readonly effort: string;
}

export interface ModelRef<TProvider extends string = string, TModel extends string = string> {
  readonly provider: TProvider;
  readonly id: TModel;
  readonly name: string;
  readonly rank: number;
  readonly efforts: ReadonlyArray<EffortRef<TProvider, TModel>>;
  readonly defaultEffortId: string | null;
  select(effort?: string | EffortRef<TProvider, TModel>): ModelSelection;
}

export type ModelInput = string | ModelRef | EffortRef | ModelTier | ModelSelection;

export function normalizeModelSelection(
  modelOrSelection?: ModelInput,
  effort?: string | EffortRef
): ModelSelection;

export interface ProviderSpec {
  readonly name: string;
  readonly supportsBranch: boolean;
  readonly supportsMoveToProject: boolean;
  readonly supportsMemoryShare: boolean;
  readonly supportsProjects: boolean;
  readonly supportsWebSearch: boolean;
  readonly supportsImageGen: boolean;
  readonly supportsDeepResearch: boolean;
  readonly supportsAudio: boolean;
}

export interface GenericSpec extends ProviderSpec {
  readonly name: "generic";
  readonly supportsBranch: true;
  readonly supportsMoveToProject: true;
  readonly supportsMemoryShare: true;
  readonly supportsProjects: true;
  readonly supportsWebSearch: true;
  readonly supportsImageGen: true;
  readonly supportsDeepResearch: true;
  readonly supportsAudio: true;
}

export interface ChatGPTSpec extends ProviderSpec {
  readonly name: "chatgpt";
  readonly supportsBranch: true;
  readonly supportsMoveToProject: true;
  readonly supportsMemoryShare: true;
  readonly supportsProjects: true;
  readonly supportsWebSearch: true;
  readonly supportsImageGen: true;
  readonly supportsDeepResearch: true;
  readonly supportsAudio: true;
}

export interface ClaudeSpec extends ProviderSpec {
  readonly name: "claude";
  readonly supportsBranch: true;
  readonly supportsMoveToProject: false;
  readonly supportsMemoryShare: false;
  readonly supportsProjects: true;
  readonly supportsWebSearch: true;
  readonly supportsImageGen: false;
  readonly supportsDeepResearch: true;
  readonly supportsAudio: true;
}

export interface GeminiSpec extends ProviderSpec {
  readonly name: "gemini";
  readonly supportsBranch: true;
  readonly supportsMoveToProject: false;
  readonly supportsMemoryShare: false;
  readonly supportsProjects: false;
  readonly supportsWebSearch: true;
  readonly supportsImageGen: true;
  readonly supportsDeepResearch: true;
  readonly supportsAudio: true;
}

export interface GrokSpec extends ProviderSpec {
  readonly name: "grok";
  readonly supportsBranch: false;
  readonly supportsMoveToProject: false;
  readonly supportsMemoryShare: false;
  readonly supportsProjects: true;
  readonly supportsWebSearch: true;
  readonly supportsImageGen: true;
  readonly supportsDeepResearch: false;
  readonly supportsAudio: true;
}

export type ProviderToolKind<P extends ProviderSpec> =
  | 0
  | (P["supportsWebSearch"] extends true ? 1 : never)
  | (P["supportsImageGen"] extends true ? 2 : never)
  | (P["supportsDeepResearch"] extends true ? 3 : never);
