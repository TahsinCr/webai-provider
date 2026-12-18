"use strict";

const path = require("node:path");
const { existsSync } = require("node:fs");

function loadNative() {
  const pkgRoot = path.resolve(__dirname, "..", "..", "..");
  const candidates = [
    path.join(
      pkgRoot,
      "prebuilds",
      `${process.platform}-${process.arch}`,
      "webaiprovider_native.node"
    ),
    path.join(pkgRoot, "build", "Release", "webaiprovider_native.node"),
    path.join(pkgRoot, "build", "Debug", "webaiprovider_native.node"),
  ];
  for (const cand of candidates) {
    if (existsSync(cand)) return require(cand);
  }
  return require(candidates[1]);
}

module.exports = loadNative();
