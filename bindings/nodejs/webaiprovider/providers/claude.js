"use strict";

const { makeEffort, makeModel } = require("./base");

const P = "claude";

function claude5Efforts(modelId) {
  return [
    makeEffort(P, modelId, "low", "Low", 0),
    makeEffort(P, modelId, "medium", "Medium", 1),
    makeEffort(P, modelId, "high", "High", 2),
    makeEffort(P, modelId, "xhigh", "Xhigh", 3),
    makeEffort(P, modelId, "max", "Max", 4),
  ];
}

const CLAUDE_OPUS_4_6_EFFORTS = [
  makeEffort(P, "claude-opus-4-6", "low", "Low", 0),
  makeEffort(P, "claude-opus-4-6", "medium", "Medium", 1),
  makeEffort(P, "claude-opus-4-6", "high", "High", 2),
  makeEffort(P, "claude-opus-4-6", "max", "Max", 3),
];

const CLAUDE_SONNET_5_EFFORTS = [
  makeEffort(P, "claude-sonnet-5", "low:auto", "Low Auto", 0),
  makeEffort(P, "claude-sonnet-5", "low:off", "Low Off", 1),
  makeEffort(P, "claude-sonnet-5", "medium:auto", "Medium Auto", 2),
  makeEffort(P, "claude-sonnet-5", "medium:off", "Medium Off", 3),
  makeEffort(P, "claude-sonnet-5", "high:auto", "High Auto", 4),
  makeEffort(P, "claude-sonnet-5", "high:off", "High Off", 5),
  makeEffort(P, "claude-sonnet-5", "xhigh:auto", "Extra High Auto", 6),
  makeEffort(P, "claude-sonnet-5", "xhigh:off", "Extra High Off", 7),
  makeEffort(P, "claude-sonnet-5", "max:auto", "Max Auto", 8),
  makeEffort(P, "claude-sonnet-5", "max:off", "Max Off", 9),
];

const CLAUDE_SONNET_4_6_EFFORTS = [
  makeEffort(P, "claude-sonnet-4-6", "low:auto", "Low Auto", 0),
  makeEffort(P, "claude-sonnet-4-6", "low:off", "Low Off", 1),
  makeEffort(P, "claude-sonnet-4-6", "medium:auto", "Medium Auto", 2),
  makeEffort(P, "claude-sonnet-4-6", "medium:off", "Medium Off", 3),
  makeEffort(P, "claude-sonnet-4-6", "high:auto", "High Auto", 4),
  makeEffort(P, "claude-sonnet-4-6", "high:off", "High Off", 5),
  makeEffort(P, "claude-sonnet-4-6", "max:auto", "Max Auto", 6),
  makeEffort(P, "claude-sonnet-4-6", "max:off", "Max Off", 7),
];

const CLAUDE_OPUS_4_5_EFFORTS = [
  makeEffort(P, "claude-opus-4-5-20251101", "low:extended", "Low Extended", 0),
  makeEffort(P, "claude-opus-4-5-20251101", "low:off", "Low Off", 1),
  makeEffort(P, "claude-opus-4-5-20251101", "medium:extended", "Medium Extended", 2),
  makeEffort(P, "claude-opus-4-5-20251101", "medium:off", "Medium Off", 3),
  makeEffort(P, "claude-opus-4-5-20251101", "high:extended", "High Extended", 4),
  makeEffort(P, "claude-opus-4-5-20251101", "high:off", "High Off", 5),
];

const CLAUDE_OPUS_4_1_EFFORTS = [
  makeEffort(P, "claude-opus-4-1-20250805-claude-ai", "extended", "Extended", 0),
  makeEffort(P, "claude-opus-4-1-20250805-claude-ai", "off", "Off", 1),
];

const FABLE_5_2 = makeModel(P, "claude-fable-5-2", "Claude Fable 5.2", 0, claude5Efforts("claude-fable-5-2"), "medium");
const OPUS_5_5 = makeModel(P, "claude-opus-5-5", "Claude Opus 5.5", 1, claude5Efforts("claude-opus-5-5"));
const SONNET_5_6 = makeModel(P, "claude-sonnet-5-6", "Claude Sonnet 5.6", 2, claude5Efforts("claude-sonnet-5-6"), "medium");
const SONNET_5_5 = makeModel(P, "claude-sonnet-5-5", "Claude Sonnet 5.5", 3, claude5Efforts("claude-sonnet-5-5"), "medium");
const HAIKU_5_5 = makeModel(P, "claude-haiku-5-5", "Claude Haiku 5.5", 4, claude5Efforts("claude-haiku-5-5"), "medium");
const FABLE_5_1 = makeModel(P, "claude-fable-5-1", "Claude Fable 5.1", 5, claude5Efforts("claude-fable-5-1"), "medium");
const FABLE_5 = makeModel(P, "claude-fable-5", "Claude Fable 5", 6, claude5Efforts("claude-fable-5"), "medium");
const OPUS_5 = makeModel(P, "claude-opus-5", "Claude Opus 5", 7, claude5Efforts("claude-opus-5"));
const OPUS_4_8 = makeModel(P, "claude-opus-4-8", "Claude Opus 4.8", 8, claude5Efforts("claude-opus-4-8"));
const OPUS_4_7 = makeModel(P, "claude-opus-4-7", "Claude Opus 4.7", 9, claude5Efforts("claude-opus-4-7"));
const OPUS_4_6 = makeModel(P, "claude-opus-4-6", "Claude Opus 4.6", 10, CLAUDE_OPUS_4_6_EFFORTS);
const OPUS_4_5 = makeModel(P, "claude-opus-4-5-20251101", "Claude Opus 4.5", 11, CLAUDE_OPUS_4_5_EFFORTS, "high:extended");
const OPUS_4_1 = makeModel(P, "claude-opus-4-1-20250805-claude-ai", "Claude Opus 4.1", 12, CLAUDE_OPUS_4_1_EFFORTS);
const OPUS_3 = makeModel(P, "claude-3-opus-20240229", "Claude Opus 3", 13);
const SONNET_5 = makeModel(P, "claude-sonnet-5", "Claude Sonnet 5", 14, CLAUDE_SONNET_5_EFFORTS, "medium:auto");
const SONNET_4_6 = makeModel(P, "claude-sonnet-4-6", "Claude Sonnet 4.6", 15, CLAUDE_SONNET_4_6_EFFORTS, "medium:auto");

const ALL = Object.freeze([
  FABLE_5_2,
  OPUS_5_5,
  SONNET_5_6,
  SONNET_5_5,
  HAIKU_5_5,
  FABLE_5_1,
  FABLE_5,
  OPUS_5,
  OPUS_4_8,
  OPUS_4_7,
  OPUS_4_6,
  OPUS_4_5,
  OPUS_4_1,
  OPUS_3,
  SONNET_5,
  SONNET_4_6,
]);

const ClaudeModels = Object.freeze({
  FABLE_5_2,
  OPUS_5_5,
  SONNET_5_6,
  SONNET_5_5,
  HAIKU_5_5,
  FABLE_5_1,
  FABLE_5,
  OPUS_5,
  OPUS_4_8,
  OPUS_4_7,
  OPUS_4_6,
  OPUS_4_5,
  OPUS_4_1,
  OPUS_3,
  SONNET_5,
  SONNET_4_6,
  ALL,
  all: () => ALL,
  find: (id) => ALL.find((m) => m.id === id) || null,
});

function defineClaudeProvider(WebAIProvider) {
  class ClaudeWebAIProvider extends WebAIProvider {
    static Models = ClaudeModels;

    static create(cookies, options = {}) {
      return WebAIProvider.create("claude", cookies, options);
    }

    static open(cookies, options = {}) {
      return WebAIProvider.open("claude", cookies, options);
    }

    static fromBrowser(options = {}) {
      return WebAIProvider.fromBrowser("claude", options);
    }

    static fromCdp(cdpHttpUrl, options = {}) {
      return WebAIProvider.fromCdp("claude", cdpHttpUrl, options);
    }

    static fromLogin(options = {}) {
      return WebAIProvider.fromLogin("claude", options);
    }

    static fromStore(storeOrPath, id, options = {}) {
      return WebAIProvider.fromStore(storeOrPath, "claude", id, options);
    }
  }
  return ClaudeWebAIProvider;
}

module.exports = { ClaudeModels, defineClaudeProvider };
