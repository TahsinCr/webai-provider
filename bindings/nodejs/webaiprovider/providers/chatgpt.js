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

const GPT_5_6_INSTANT = makeModel(P, "gpt-5-6-instant", "GPT-5.6 Instant", 0);
const GPT_5_6_THINKING = makeModel(P, "gpt-5-6-thinking", "GPT-5.6 Thinking", 1, GPT_5_6_THINKING_EFFORTS);
const GPT_5_6_THINKING_MINI = makeModel(P, "gpt-5-6-t-mini", "GPT-5.6 Thinking Mini", 2);
const GPT_6_INSTANT = makeModel(P, "gpt-6-instant", "GPT-6 Instant", 3);
const GPT_6_THINKING = makeModel(P, "gpt-6-thinking", "GPT-6 Thinking", 4, GPT_6_THINKING_EFFORTS);
const GPT_6_THINKING_MINI = makeModel(P, "gpt-6-t-mini", "GPT-6 Thinking Mini", 5);
const GPT_6_2_AUTO = makeModel(P, "gpt-6-2", "GPT-6.2 Auto", 6);
const GPT_6_2_INSTANT = makeModel(P, "gpt-6-2-instant", "GPT-6.2 Instant", 7);
const GPT_6_2_THINKING = makeModel(P, "gpt-6-2-thinking", "GPT-6.2 Thinking", 8, GPT_6_2_THINKING_EFFORTS);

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
