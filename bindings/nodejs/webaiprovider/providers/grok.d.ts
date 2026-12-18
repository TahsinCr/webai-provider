import type { ModelRef, GrokSpec } from "./base";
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

export const GrokModels: {
  readonly AUTO: ModelRef<"grok", "auto">;
  readonly GROK_3: ModelRef<"grok", "fast">;
  readonly GROK_4_7_EXPERT: ModelRef<"grok", "expert">;
  readonly GROK_4_7_HEAVY: ModelRef<"grok", "heavy">;
  readonly ALL: ReadonlyArray<ModelRef<"grok", string>>;
  all(): ReadonlyArray<ModelRef<"grok", string>>;
  find(id: string): ModelRef<"grok", string> | null;
};

export class GrokWebAIProvider extends WebAIProvider<GrokSpec> {
  static readonly Models: typeof GrokModels;
  static create(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): GrokWebAIProvider;
  static open(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): Promise<GrokWebAIProvider>;
  static fromBrowser(
    options?: ProviderOptions & AccountFromBrowserOptions & { open?: boolean }
  ): Promise<GrokWebAIProvider>;
  static fromCdp(
    cdpHttpUrl: string,
    options?: ProviderOptions & AccountFromCdpOptions & { open?: boolean }
  ): Promise<GrokWebAIProvider>;
  static fromLogin(
    options?: ProviderOptions & AccountFromLoginOptions & { open?: boolean }
  ): Promise<GrokWebAIProvider>;
  static fromStore(
    storeOrPath: CredentialStore | string,
    id: string,
    options?: ProviderOptions & AccountFromCookiesOptions & { open?: boolean }
  ): Promise<GrokWebAIProvider>;
}
