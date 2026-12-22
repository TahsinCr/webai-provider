import type { ModelRef, ClaudeSpec } from "./base";
import type { CredentialStore } from "../store";
import type {
  Account,
  AccountFromBrowserOptions,
  AccountFromCdpOptions,
  AccountFromCookiesOptions,
  AccountFromLoginOptions,
  ProviderOptions,
  WebAIProvider,
} from "../index";

export const ClaudeModels: {
  readonly FABLE_5_2: ModelRef<"claude", "claude-fable-5-2">;
  readonly OPUS_5_5: ModelRef<"claude", "claude-opus-5-5">;
  readonly SONNET_5_6: ModelRef<"claude", "claude-sonnet-5-6">;
  readonly SONNET_5_5: ModelRef<"claude", "claude-sonnet-5-5">;
  readonly HAIKU_5_5: ModelRef<"claude", "claude-haiku-5-5">;
  readonly FABLE_5_1: ModelRef<"claude", "claude-fable-5-1">;
  readonly FABLE_5: ModelRef<"claude", "claude-fable-5">;
  readonly OPUS_5: ModelRef<"claude", "claude-opus-5">;
  readonly OPUS_4_8: ModelRef<"claude", "claude-opus-4-8">;
  readonly OPUS_4_7: ModelRef<"claude", "claude-opus-4-7">;
  readonly OPUS_4_6: ModelRef<"claude", "claude-opus-4-6">;
  readonly OPUS_4_5: ModelRef<"claude", "claude-opus-4-5-20251101">;
  readonly OPUS_4_1: ModelRef<"claude", "claude-opus-4-1-20250805-claude-ai">;
  readonly OPUS_3: ModelRef<"claude", "claude-3-opus-20240229">;
  readonly SONNET_5: ModelRef<"claude", "claude-sonnet-5">;
  readonly SONNET_4_6: ModelRef<"claude", "claude-sonnet-4-6">;
  readonly ALL: ReadonlyArray<ModelRef<"claude", string>>;
  all(): ReadonlyArray<ModelRef<"claude", string>>;
  find(id: string): ModelRef<"claude", string> | null;
};

export class ClaudeWebAIProvider extends WebAIProvider<ClaudeSpec> {
  static readonly Models: typeof ClaudeModels;
  static create(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): ClaudeWebAIProvider;
  static open(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): Promise<ClaudeWebAIProvider>;
  static fromBrowser(
    options?: ProviderOptions & AccountFromBrowserOptions & { open?: boolean }
  ): Promise<ClaudeWebAIProvider>;
  static fromCdp(
    cdpHttpUrl: string,
    options?: ProviderOptions & AccountFromCdpOptions & { open?: boolean }
  ): Promise<ClaudeWebAIProvider>;
  static fromLogin(
    options?: ProviderOptions & AccountFromLoginOptions & { open?: boolean }
  ): Promise<ClaudeWebAIProvider>;
  static fromStore(
    storeOrPath: CredentialStore | string,
    id: string,
    options?: ProviderOptions & AccountFromCookiesOptions & { open?: boolean }
  ): Promise<ClaudeWebAIProvider>;
}
