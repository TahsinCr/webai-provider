"use strict";

const { makeModel } = require("./base");

const P = "grok";

const AUTO = makeModel(P, "auto", "Grok Auto", 0);
const GROK_3 = makeModel(P, "fast", "Grok 3", 1);
const GROK_4_7_EXPERT = makeModel(P, "expert", "Grok 4.7 Expert", 2);
const GROK_4_7_HEAVY = makeModel(P, "heavy", "Grok 4.7 Heavy", 3);

const ALL = Object.freeze([AUTO, GROK_3, GROK_4_7_EXPERT, GROK_4_7_HEAVY]);

const GrokModels = Object.freeze({
  AUTO,
  GROK_3,
  GROK_4_7_EXPERT,
  GROK_4_7_HEAVY,
  ALL,
  all: () => ALL,
  find: (id) => ALL.find((m) => m.id === id) || null,
});

function defineGrokProvider(WebAIProvider) {
  class GrokWebAIProvider extends WebAIProvider {
    static Models = GrokModels;

    static create(cookies, options = {}) {
      return WebAIProvider.create("grok", cookies, options);
    }

    static open(cookies, options = {}) {
      return WebAIProvider.open("grok", cookies, options);
    }

    static fromBrowser(options = {}) {
      return WebAIProvider.fromBrowser("grok", options);
    }

    static fromCdp(cdpHttpUrl, options = {}) {
      return WebAIProvider.fromCdp("grok", cdpHttpUrl, options);
    }

    static fromLogin(options = {}) {
      return WebAIProvider.fromLogin("grok", options);
    }

    static fromStore(storeOrPath, id, options = {}) {
      return WebAIProvider.fromStore(storeOrPath, "grok", id, options);
    }
  }
  return GrokWebAIProvider;
}

module.exports = { GrokModels, defineGrokProvider };
