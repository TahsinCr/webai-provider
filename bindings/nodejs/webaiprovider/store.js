"use strict";

const fs = require("node:fs");
const path = require("node:path");

class MemoryCredentialStore {
  constructor() {
    this._entries = new Map();
  }

  _key(provider, id) {
    return `${String(provider).toLowerCase()}:${id}`;
  }

  async save(account) {
    const entry = {
      provider: String(account.provider).toLowerCase(),
      id: String(account.id),
      name: account.name ? String(account.name) : "",
      cookies: { ...(account.cookies || {}) },
    };
    this._entries.set(this._key(entry.provider, entry.id), entry);
  }

  async load(provider, id) {
    const found = this._entries.get(this._key(provider, id));
    return found ? { ...found, cookies: { ...found.cookies } } : null;
  }

  async delete(provider, id) {
    return this._entries.delete(this._key(provider, id));
  }

  async list(provider) {
    const filter = provider ? String(provider).toLowerCase() : null;
    const out = [];
    for (const item of this._entries.values()) {
      if (!filter || item.provider === filter) {
        out.push({ ...item, cookies: { ...item.cookies } });
      }
    }
    return out;
  }
}

class FileCredentialStore {
  constructor(filePath) {
    this.path = path.resolve(filePath);
  }

  _readAll() {
    if (!fs.existsSync(this.path)) return new Map();
    const raw = fs.readFileSync(this.path, "utf8");
    const parsed = JSON.parse(raw);
    const map = new Map();
    if (Array.isArray(parsed.accounts)) {
      for (const item of parsed.accounts) {
        if (!item || !item.provider || !item.id) continue;
        const entry = {
          provider: String(item.provider).toLowerCase(),
          id: String(item.id),
          name: item.name ? String(item.name) : "",
          cookies: { ...(item.cookies || {}) },
        };
        map.set(`${entry.provider}:${entry.id}`, entry);
      }
    }
    return map;
  }

  _writeAll(map) {
    const dir = path.dirname(this.path);
    if (dir) fs.mkdirSync(dir, { recursive: true });
    const payload = JSON.stringify(
      { schema_version: 1, accounts: Array.from(map.values()) },
      null,
      2
    );
    const tmp = `${this.path}.tmp`;
    fs.writeFileSync(tmp, payload, { encoding: "utf8", mode: 0o600 });
    fs.renameSync(tmp, this.path);
  }

  async save(account) {
    const map = this._readAll();
    const entry = {
      provider: String(account.provider).toLowerCase(),
      id: String(account.id),
      name: account.name ? String(account.name) : "",
      cookies: { ...(account.cookies || {}) },
    };
    map.set(`${entry.provider}:${entry.id}`, entry);
    this._writeAll(map);
  }

  async load(provider, id) {
    const map = this._readAll();
    const found = map.get(`${String(provider).toLowerCase()}:${id}`);
    return found ? { ...found, cookies: { ...found.cookies } } : null;
  }

  async delete(provider, id) {
    const map = this._readAll();
    const removed = map.delete(`${String(provider).toLowerCase()}:${id}`);
    if (removed) this._writeAll(map);
    return removed;
  }

  async list(provider) {
    const filter = provider ? String(provider).toLowerCase() : null;
    const map = this._readAll();
    const out = [];
    for (const item of map.values()) {
      if (!filter || item.provider === filter) {
        out.push({ ...item, cookies: { ...item.cookies } });
      }
    }
    return out;
  }
}

module.exports = { MemoryCredentialStore, FileCredentialStore };
