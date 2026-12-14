"use strict";

const path = require("node:path");
const { existsSync } = require("node:fs");
const { translateNativeError } = existsSync(path.join(__dirname, "../webaiprovider/errors.js"))
  ? require("../webaiprovider/errors")
  : require("webaiprovider/errors");

const native = require(
  path.resolve(__dirname, "build", "Release", "webaiprovider_browser_auth_native.node")
);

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

module.exports = { abiVersion, listProfiles, extractCookies, extractCookiesFromProfile, cdpExtractCookies };
