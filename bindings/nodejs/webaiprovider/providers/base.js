"use strict";

const Models = Object.freeze({
  Auto: "auto",
  Low: "low",
  Medium: "medium",
  High: "high",
});

function makeEffort(provider, modelId, id, name, rank) {
  return Object.freeze({ provider, modelId, id, name, rank });
}

function makeModel(provider, id, name, rank, efforts = [], defaultEffortId = null) {
  const frozenEfforts = Object.freeze(efforts.slice());
  return Object.freeze({
    provider,
    id,
    name,
    rank,
    efforts: frozenEfforts,
    defaultEffortId,
    select(effort) {
      if (effort == null) {
        return Object.freeze({ model: id, effort: "" });
      }
      const effortId = typeof effort === "string" ? effort : effort.id;
      if (typeof effortId !== "string") {
        throw new TypeError("effort must be a string or EffortRef");
      }
      return Object.freeze({ model: id, effort: effortId });
    },
  });
}

function isEffortRef(v) {
  return Boolean(v && typeof v === "object" && typeof v.modelId === "string" && typeof v.id === "string");
}

function isModelRef(v) {
  return Boolean(v && typeof v === "object" && !isEffortRef(v) && typeof v.id === "string" && Array.isArray(v.efforts));
}

function normalizeModelSelection(modelOrSelection, effort) {
  let outModel = "";
  let outEffort = "";

  if (modelOrSelection != null) {
    if (typeof modelOrSelection === "string") {
      outModel = modelOrSelection;
    } else if (isEffortRef(modelOrSelection)) {
      outModel = modelOrSelection.modelId;
      outEffort = modelOrSelection.id;
    } else if (isModelRef(modelOrSelection)) {
      outModel = modelOrSelection.id;
    } else if (typeof modelOrSelection === "object" && typeof modelOrSelection.model === "string") {
      outModel = modelOrSelection.model;
      if (typeof modelOrSelection.effort === "string") outEffort = modelOrSelection.effort;
    } else {
      throw new TypeError("model must be a string, ModelRef, EffortRef, or selection object");
    }
  }

  if (effort != null) {
    if (typeof effort === "string") {
      outEffort = effort;
    } else if (isEffortRef(effort)) {
      outEffort = effort.id;
      if (!outModel) outModel = effort.modelId;
    } else {
      throw new TypeError("effort must be a string or EffortRef");
    }
  }

  return { model: outModel, effort: outEffort };
}

module.exports = {
  Models,
  makeEffort,
  makeModel,
  isEffortRef,
  isModelRef,
  normalizeModelSelection,
};
