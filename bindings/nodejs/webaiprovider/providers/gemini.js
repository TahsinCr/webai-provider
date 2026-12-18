"use strict";

const { makeEffort, makeModel } = require("./base");

const P = "gemini";

function geminiEfforts(modelId) {
  return [
    makeEffort(P, modelId, "standard", "Standard", 0),
    makeEffort(P, modelId, "medium", "Medium", 1),
    makeEffort(P, modelId, "extended", "Extended", 2),
  ];
}

const HYDROGEN = makeModel(P, "gemini-hydrogen", "Gemini 4 Hydrogen", 0, geminiEfforts("gemini-hydrogen"));
const NEON = makeModel(P, "gemini-neon", "Gemini 4 Neon", 1, geminiEfforts("gemini-neon"));
const CARBON = makeModel(P, "gemini-carbon", "Gemini 4 Carbon", 2, geminiEfforts("gemini-carbon"));

const ALL = Object.freeze([HYDROGEN, NEON, CARBON]);

const GeminiModels = Object.freeze({
  HYDROGEN,
  NEON,
  CARBON,
  ALL,
  all: () => ALL,
  find: (id) => ALL.find((m) => m.id === id) || null,
});

function defineGeminiProvider(WebAIProvider) {
  class GeminiWebAIProvider extends WebAIProvider {
    static Models = GeminiModels;

    static create(cookies, options = {}) {
      return WebAIProvider.create("gemini", cookies, options);
    }

    static open(cookies, options = {}) {
      return WebAIProvider.open("gemini", cookies, options);
    }

    static fromBrowser(options = {}) {
      return WebAIProvider.fromBrowser("gemini", options);
    }

    static fromCdp(cdpHttpUrl, options = {}) {
      return WebAIProvider.fromCdp("gemini", cdpHttpUrl, options);
    }

    static fromLogin(options = {}) {
      return WebAIProvider.fromLogin("gemini", options);
    }

    static fromStore(storeOrPath, id, options = {}) {
      return WebAIProvider.fromStore(storeOrPath, "gemini", id, options);
    }
  }
  return GeminiWebAIProvider;
}

module.exports = { GeminiModels, defineGeminiProvider };
