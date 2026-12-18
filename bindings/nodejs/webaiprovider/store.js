"use strict";

const path = require("node:path");
const native = require("./native");
const { translateNativeError } = require("./errors");

function wrapSync(fn) {
  try {
    return fn();
  } catch (err) {
    throw translateNativeError(err);
  }
}

function normalizeEntry(account) {
  return {
    provider: String(account.provider).toLowerCase(),
    id: String(account.id),
    name: account.name ? String(account.name) : "",
    cookies: { ...(account.cookies || {}) },
  };
}

class NativeCredentialStore {
  constructor(handle) {
    this._handle = handle;
  }

  _key(provider, id) {
    return `${String(provider).toLowerCase()}:${id}`;
  }

  async save(account) {
    const entry = normalizeEntry(account);
    const key = this._key(entry.provider, entry.id);
    wrapSync(() => native.storeSave(this._handle, key, JSON.stringify(entry)));
  }

  async load(provider, id) {
    const key = this._key(provider, id);
    const raw = wrapSync(() => native.storeLoad(this._handle, key));
    if (raw === null) return null;
    const parsed = JSON.parse(raw);
    return {
      provider: String(parsed.provider || provider).toLowerCase(),
      id: String(parsed.id || id),
      name: parsed.name ? String(parsed.name) : "",
      cookies: { ...(parsed.cookies || {}) },
    };
  }

  async delete(provider, id) {
    const key = this._key(provider, id);
    const existed = wrapSync(() => native.storeLoad(this._handle, key)) !== null;
    wrapSync(() => native.storeDelete(this._handle, key));
    return existed;
  }

  async list(provider) {
    const filter = provider ? String(provider).toLowerCase() : null;
    const keys = JSON.parse(wrapSync(() => native.storeListKeys(this._handle)));
    const out = [];
    for (const key of keys) {
      if (filter && !key.startsWith(`${filter}:`)) continue;
      const raw = wrapSync(() => native.storeLoad(this._handle, key));
      if (raw === null) continue;
      const parsed = JSON.parse(raw);
      out.push({
        provider: String(parsed.provider || "").toLowerCase(),
        id: String(parsed.id || ""),
        name: parsed.name ? String(parsed.name) : "",
        cookies: { ...(parsed.cookies || {}) },
      });
    }
    return out;
  }
}

class MemoryCredentialStore extends NativeCredentialStore {
  constructor() {
    super(wrapSync(() => native.storeCreateMemory(null)));
  }
}

class FileCredentialStore extends NativeCredentialStore {
  constructor(filePath) {
    const resolved = path.resolve(filePath);
    super(wrapSync(() => native.storeCreateFile(null, resolved)));
    this.path = resolved;
  }
}

module.exports = { MemoryCredentialStore, FileCredentialStore };
