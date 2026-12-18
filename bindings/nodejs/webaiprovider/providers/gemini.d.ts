import type { ModelRef, GeminiSpec } from "./base";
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

export const GeminiModels: {
  readonly HYDROGEN: ModelRef<"gemini", "gemini-hydrogen">;
  readonly NEON: ModelRef<"gemini", "gemini-neon">;
  readonly CARBON: ModelRef<"gemini", "gemini-carbon">;
  readonly ALL: ReadonlyArray<ModelRef<"gemini", string>>;
  all(): ReadonlyArray<ModelRef<"gemini", string>>;
  find(id: string): ModelRef<"gemini", string> | null;
};

export class GeminiWebAIProvider extends WebAIProvider<GeminiSpec> {
  static readonly Models: typeof GeminiModels;
  static create(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): GeminiWebAIProvider;
  static open(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): Promise<GeminiWebAIProvider>;
  static fromBrowser(
    options?: ProviderOptions & AccountFromBrowserOptions & { open?: boolean }
  ): Promise<GeminiWebAIProvider>;
  static fromCdp(
    cdpHttpUrl: string,
    options?: ProviderOptions & AccountFromCdpOptions & { open?: boolean }
  ): Promise<GeminiWebAIProvider>;
  static fromLogin(
    options?: ProviderOptions & AccountFromLoginOptions & { open?: boolean }
  ): Promise<GeminiWebAIProvider>;
  static fromStore(
    storeOrPath: CredentialStore | string,
    id: string,
    options?: ProviderOptions & AccountFromCookiesOptions & { open?: boolean }
  ): Promise<GeminiWebAIProvider>;
}
