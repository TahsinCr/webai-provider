"use strict";

const path = require("node:path");
const { existsSync } = require("node:fs");
const { translateNativeError } = existsSync(path.join(__dirname, "../webaiprovider/errors.js"))
  ? require("../webaiprovider/errors")
  : require("webai-provider/errors");

const native = (() => {
  const candidates = [
    path.join(
      __dirname,
      "prebuilds",
      `${process.platform}-${process.arch}`,
      "webaiprovider_browser_auth_native.node"
    ),
    path.join(__dirname, "build", "Release", "webaiprovider_browser_auth_native.node"),
    path.join(__dirname, "build", "Debug", "webaiprovider_browser_auth_native.node"),
  ];
  for (const cand of candidates) {
    if (existsSync(cand)) return require(cand);
  }
  return require(candidates[1]);
})();

async function wrapAsync(p) {
  try {
    return await p;
  } catch (err) {
    throw translateNativeError(err);
  }
}

const abiVersion = () => native.abiVersion();
const listProfiles = (browserSelector = "") => wrapAsync(native.listProfiles(browserSelector));
const extractCookies = (provider, browserSelector = "", profileId = "") =>
  wrapAsync(native.extractCookies(provider, browserSelector, profileId));
const extractCookiesFromProfile = (provider, family, cookiesPath, keyFilePath = "") =>
  wrapAsync(native.extractCookiesFromProfile(provider, family, cookiesPath, keyFilePath));
const cdpExtractCookies = (provider, cdpHttpUrl, timeoutMs = 5000) =>
  wrapAsync(native.cdpExtractCookies(provider, cdpHttpUrl, timeoutMs));
const loginInteractive = (provider, options = {}) => {
  const {
    browserSelector = "",
    profileId = "",
    timeoutMs = 120000,
    headless = false,
  } = options || {};
  return wrapAsync(
    native.loginInteractive(
      provider,
      browserSelector,
      profileId,
      timeoutMs,
      Boolean(headless)
    )
  );
};

module.exports = {
  abiVersion,
  listProfiles,
  extractCookies,
  extractCookiesFromProfile,
  cdpExtractCookies,
  loginInteractive,
};
