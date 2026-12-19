import type { ModelRef, ChatGPTSpec } from "./base";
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

export const ChatGPTModels: {
  readonly GPT_5_6_INSTANT: ModelRef<"chatgpt", "gpt-5-6-instant">;
  readonly GPT_5_6_THINKING: ModelRef<"chatgpt", "gpt-5-6-thinking">;
  readonly GPT_5_6_THINKING_MINI: ModelRef<"chatgpt", "gpt-5-6-t-mini">;
  readonly GPT_6_INSTANT: ModelRef<"chatgpt", "gpt-6-instant">;
  readonly GPT_6_THINKING: ModelRef<"chatgpt", "gpt-6-thinking">;
  readonly GPT_6_THINKING_MINI: ModelRef<"chatgpt", "gpt-6-t-mini">;
  readonly GPT_6_2_AUTO: ModelRef<"chatgpt", "gpt-6-2">;
  readonly GPT_6_2_INSTANT: ModelRef<"chatgpt", "gpt-6-2-instant">;
  readonly GPT_6_2_THINKING: ModelRef<"chatgpt", "gpt-6-2-thinking">;
  readonly GPT_5_6_SOL_WM: ModelRef<"chatgpt", "gpt-5.6-sol-wm">;
  readonly GPT_5_6_TERRA_WM: ModelRef<"chatgpt", "gpt-5.6-terra-wm">;
  readonly GPT_5_6_LUNA_WM: ModelRef<"chatgpt", "gpt-5.6-luna-wm">;
  readonly GPT_6_ASTRA_WM: ModelRef<"chatgpt", "gpt-6-astra-wm">;
  readonly GPT_6_SOL_WM: ModelRef<"chatgpt", "gpt-6-sol-wm">;
  readonly GPT_6_LUNA_WM: ModelRef<"chatgpt", "gpt-6-luna-wm">;
  readonly GPT_6_1_SOL_WM: ModelRef<"chatgpt", "gpt-6.1-sol-wm">;
  readonly GPT_6_1_TERRA_WM: ModelRef<"chatgpt", "gpt-6.1-terra-wm">;
  readonly GPT_6_2_THINKING_WM: ModelRef<"chatgpt", "gpt-6-2-thinking-wm">;
  readonly GPT_6_2_SOL_WM: ModelRef<"chatgpt", "gpt-6.2-sol-wm">;
  readonly GPT_6_2_ASTRA_WM: ModelRef<"chatgpt", "gpt-6.2-astra-wm">;
  readonly GPT_6_3_ASTRA_WM: ModelRef<"chatgpt", "gpt-6.3-astra-wm">;
  readonly ALL: ReadonlyArray<ModelRef<"chatgpt", string>>;
  all(): ReadonlyArray<ModelRef<"chatgpt", string>>;
  find(id: string): ModelRef<"chatgpt", string> | null;
};

export class ChatGPTWebAIProvider extends WebAIProvider<ChatGPTSpec> {
  static readonly Models: typeof ChatGPTModels;
  static create(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): ChatGPTWebAIProvider;
  static open(
    cookies: Record<string, string> | Account,
    options?: ProviderOptions
  ): Promise<ChatGPTWebAIProvider>;
  static fromBrowser(
    options?: ProviderOptions & AccountFromBrowserOptions & { open?: boolean }
  ): Promise<ChatGPTWebAIProvider>;
  static fromCdp(
    cdpHttpUrl: string,
    options?: ProviderOptions & AccountFromCdpOptions & { open?: boolean }
  ): Promise<ChatGPTWebAIProvider>;
  static fromLogin(
    options?: ProviderOptions & AccountFromLoginOptions & { open?: boolean }
  ): Promise<ChatGPTWebAIProvider>;
  static fromStore(
    storeOrPath: CredentialStore | string,
    id: string,
    options?: ProviderOptions & AccountFromCookiesOptions & { open?: boolean }
  ): Promise<ChatGPTWebAIProvider>;
}
