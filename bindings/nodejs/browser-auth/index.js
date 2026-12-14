"use strict";

const path = require("node:path");
const { translateNativeError } = require("../webaiprovider/errors");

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

module.exports = {
  abiVersion: () => native.abiVersion(),
  listProfiles: (browserSelector = "") => wrapAsync(native.listProfiles(browserSelector)),
  extractCookies: (provider, browserSelector = "", profileId = "") =>
    wrapAsync(native.extractCookies(provider, browserSelector, profileId)),
  extractCookiesFromProfile: (provider, family, cookiesPath, keyFilePath = "") =>
    wrapAsync(native.extractCookiesFromProfile(provider, family, cookiesPath, keyFilePath)),
  cdpExtractCookies: (provider, cdpHttpUrl, timeoutMs = 5000) =>
    wrapAsync(native.cdpExtractCookies(provider, cdpHttpUrl, timeoutMs)),
};
