"use strict";

const { makeEffort, makeModel } = require("./base");

const P = "chatgpt";

const GPT_5_6_THINKING_EFFORTS = [
  makeEffort(P, "gpt-5-6-thinking", "standard", "Medium", 0),
  makeEffort(P, "gpt-5-6-thinking", "extended", "High", 1),
];
const GPT_6_THINKING_EFFORTS = [
  makeEffort(P, "gpt-6-thinking", "standard", "Medium", 0),
  makeEffort(P, "gpt-6-thinking", "extended", "High", 1),
];
const GPT_6_2_THINKING_EFFORTS = [
  makeEffort(P, "gpt-6-2-thinking", "standard", "Medium", 0),
  makeEffort(P, "gpt-6-2-thinking", "extended", "High", 1),
];

function wmEfforts(modelId) {
  return [
    makeEffort(P, modelId, "min", "Min", 0),
    makeEffort(P, modelId, "standard", "Standard", 1),
    makeEffort(P, modelId, "extended", "Extended", 2),
    makeEffort(P, modelId, "xhigh", "Extra High", 3),
    makeEffort(P, modelId, "max", "Max", 4),
  ];
}

const GPT_5_6_INSTANT = makeModel(P, "gpt-5-6-instant", "GPT-5.6 Instant", 0);
const GPT_5_6_THINKING = makeModel(P, "gpt-5-6-thinking", "GPT-5.6 Thinking", 1, GPT_5_6_THINKING_EFFORTS);
const GPT_5_6_THINKING_MINI = makeModel(P, "gpt-5-6-t-mini", "GPT-5.6 Thinking Mini", 2);
const GPT_6_INSTANT = makeModel(P, "gpt-6-instant", "GPT-6 Instant", 3);
const GPT_6_THINKING = makeModel(P, "gpt-6-thinking", "GPT-6 Thinking", 4, GPT_6_THINKING_EFFORTS);
const GPT_6_THINKING_MINI = makeModel(P, "gpt-6-t-mini", "GPT-6 Thinking Mini", 5);
const GPT_6_2_AUTO = makeModel(P, "gpt-6-2", "GPT-6.2 Auto", 6);
const GPT_6_2_INSTANT = makeModel(P, "gpt-6-2-instant", "GPT-6.2 Instant", 7);
const GPT_6_2_THINKING = makeModel(P, "gpt-6-2-thinking", "GPT-6.2 Thinking", 8, GPT_6_2_THINKING_EFFORTS);
const GPT_5_6_SOL_WM = makeModel(P, "gpt-5.6-sol-wm", "GPT-5.6 Sol", 9, wmEfforts("gpt-5.6-sol-wm"), "min");
const GPT_5_6_TERRA_WM = makeModel(P, "gpt-5.6-terra-wm", "GPT-5.6 Terra", 10, wmEfforts("gpt-5.6-terra-wm"), "standard");
const GPT_5_6_LUNA_WM = makeModel(P, "gpt-5.6-luna-wm", "GPT-5.6 Luna", 11, wmEfforts("gpt-5.6-luna-wm"), "standard");
const GPT_6_ASTRA_WM = makeModel(P, "gpt-6-astra-wm", "GPT-6 Astra", 12, wmEfforts("gpt-6-astra-wm"), "min");
const GPT_6_SOL_WM = makeModel(P, "gpt-6-sol-wm", "GPT-6 Sol", 13, wmEfforts("gpt-6-sol-wm"), "min");
const GPT_6_LUNA_WM = makeModel(P, "gpt-6-luna-wm", "GPT-6 Luna", 14, wmEfforts("gpt-6-luna-wm"), "standard");
const GPT_6_1_SOL_WM = makeModel(P, "gpt-6.1-sol-wm", "GPT-6.1 Sol", 15, wmEfforts("gpt-6.1-sol-wm"), "min");
const GPT_6_1_TERRA_WM = makeModel(P, "gpt-6.1-terra-wm", "GPT-6.1 Terra", 16, wmEfforts("gpt-6.1-terra-wm"), "min");
const GPT_6_2_THINKING_WM = makeModel(P, "gpt-6-2-thinking-wm", "GPT-6.2", 17, wmEfforts("gpt-6-2-thinking-wm"), "standard");
const GPT_6_2_SOL_WM = makeModel(P, "gpt-6.2-sol-wm", "GPT-6.2 Sol", 18, wmEfforts("gpt-6.2-sol-wm"), "min");
const GPT_6_2_ASTRA_WM = makeModel(P, "gpt-6.2-astra-wm", "GPT-6.2 Astra", 19, wmEfforts("gpt-6.2-astra-wm"), "min");
const GPT_6_3_ASTRA_WM = makeModel(P, "gpt-6.3-astra-wm", "GPT-6.3 Astra", 20, wmEfforts("gpt-6.3-astra-wm"), "min");

const ALL = Object.freeze([
  GPT_5_6_INSTANT,
  GPT_5_6_THINKING,
  GPT_5_6_THINKING_MINI,
  GPT_6_INSTANT,
  GPT_6_THINKING,
  GPT_6_THINKING_MINI,
  GPT_6_2_AUTO,
  GPT_6_2_INSTANT,
  GPT_6_2_THINKING,
  GPT_5_6_SOL_WM,
  GPT_5_6_TERRA_WM,
  GPT_5_6_LUNA_WM,
  GPT_6_ASTRA_WM,
  GPT_6_SOL_WM,
  GPT_6_LUNA_WM,
  GPT_6_1_SOL_WM,
  GPT_6_1_TERRA_WM,
  GPT_6_2_THINKING_WM,
  GPT_6_2_SOL_WM,
  GPT_6_2_ASTRA_WM,
  GPT_6_3_ASTRA_WM,
]);

const ChatGPTModels = Object.freeze({
  GPT_5_6_INSTANT,
  GPT_5_6_THINKING,
  GPT_5_6_THINKING_MINI,
  GPT_6_INSTANT,
  GPT_6_THINKING,
  GPT_6_THINKING_MINI,
  GPT_6_2_AUTO,
  GPT_6_2_INSTANT,
  GPT_6_2_THINKING,
  GPT_5_6_SOL_WM,
  GPT_5_6_TERRA_WM,
  GPT_5_6_LUNA_WM,
  GPT_6_ASTRA_WM,
  GPT_6_SOL_WM,
  GPT_6_LUNA_WM,
  GPT_6_1_SOL_WM,
  GPT_6_1_TERRA_WM,
  GPT_6_2_THINKING_WM,
  GPT_6_2_SOL_WM,
  GPT_6_2_ASTRA_WM,
  GPT_6_3_ASTRA_WM,
  ALL,
  all: () => ALL,
  find: (id) => ALL.find((m) => m.id === id) || null,
});

function defineChatGPTProvider(WebAIProvider) {
  class ChatGPTWebAIProvider extends WebAIProvider {
    static Models = ChatGPTModels;

    static create(cookies, options = {}) {
      return WebAIProvider.create("chatgpt", cookies, options);
    }

    static open(cookies, options = {}) {
      return WebAIProvider.open("chatgpt", cookies, options);
    }

    static fromBrowser(options = {}) {
      return WebAIProvider.fromBrowser("chatgpt", options);
    }

    static fromCdp(cdpHttpUrl, options = {}) {
      return WebAIProvider.fromCdp("chatgpt", cdpHttpUrl, options);
    }

    static fromLogin(options = {}) {
      return WebAIProvider.fromLogin("chatgpt", options);
    }

    static fromStore(storeOrPath, id, options = {}) {
      return WebAIProvider.fromStore(storeOrPath, "chatgpt", id, options);
    }
  }
  return ChatGPTWebAIProvider;
}

module.exports = { ChatGPTModels, defineChatGPTProvider };
