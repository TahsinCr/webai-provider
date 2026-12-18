"use strict";

const { AmbiguousMatchError, WebAIProviderError, OperationCancelledError } = require("./errors");

function count(value) {
  if (!Number.isSafeInteger(value) || value < 0) throw new RangeError("Expected a non-negative integer");
  return value;
}

// Search IDs and labels with one comparison mode, matching Python's query flags.
function matcher(query, { exact, startsWith, endsWith } = {}) {
  if (typeof query !== "string") throw new TypeError("Expected a string query");
  if ([exact, startsWith, endsWith].filter(Boolean).length > 1) {
    throw new TypeError("Choose only one of exact, startsWith or endsWith");
  }
  const needle = query.toLowerCase();
  return value => {
    if (typeof value !== "string") return false;
    const text = value.toLowerCase();
    if (exact) return text === needle;
    if (startsWith) return text.startsWith(needle);
    if (endsWith) return text.endsWith(needle);
    return text.includes(needle);
  };
}

function single(items) {
  if (items.length > 1) throw new AmbiguousMatchError("Multiple matches", { status: 9, code: "ambiguous_match" });
  return items[0] ?? null;
}

// Retain the existing one-page list() contract. Each iterator owns its cursor.
function collection(list) {
  async function* iterate({ cursor = "", limit = 50, pageSize = 50, predicate } = {}) {
    let remaining = count(limit);
    if (predicate != null && typeof predicate !== "function") throw new TypeError("Expected a predicate");
    if (!count(pageSize) || pageSize > 0xffffffff) throw new RangeError("Invalid pageSize");
    const seen = new Set();
    while (remaining > 0) {
      if (typeof cursor !== "string" || seen.has(cursor)) {
        throw new WebAIProviderError("Invalid or repeated page cursor", { code: "invalid_cursor" });
      }
      seen.add(cursor);
      const page = await list({ cursor, limit: Math.min(pageSize, remaining) });
      for (const item of page.items) {
        if (predicate && !predicate(item)) continue;
        yield item;
        if (--remaining === 0) return;
      }
      if (!page.nextCursor) return;
      cursor = page.nextCursor;
    }
  }
  async function all(options) {
    const matches = [];
    for await (const item of iterate(options)) matches.push(item);
    return matches;
  }
  async function first(options) {
    for await (const item of iterate(options)) return item;
    return null;
  }
  const matching = (query, options = {}) => {
    const match = matcher(query, options);
    const { predicate } = options;
    if (predicate != null && typeof predicate !== "function") throw new TypeError("Expected a predicate");
    return { ...options, predicate: item => (!predicate || predicate(item)) &&
      (match(item.id) || match(item.name ?? item.title)) };
  };
  return {
    list, iterate, all, first,
    async last(options) {
      let last = null;
      for await (const item of iterate(options)) last = item;
      return last;
    },
    async single(options) {
      const items = await all({ ...options, limit: 2 });
      return single(items);
    },
    async find(query, options = {}) {
      const filtered = matching(query, options);
      if (options.single) return single(await all({ ...filtered, limit: 2 }));
      if (options.last) {
        let match = null;
        for await (const item of iterate(filtered)) match = item;
        return match;
      }
      return first(filtered);
    },
    async search(query, options) { return all(matching(query, options)); },
  };
}

// Stable top-level order, then project order. No more than four list calls
// in flight. The native list ABI cannot interrupt an already issued request.
async function allWithProjects(provider, { limit = 50, projectLimit = Math.max(4, limit),
  pageSize = 50, concurrency = 4, signal } = {}, capability) {
  count(limit);
  count(projectLimit);
  if (!count(concurrency) || concurrency > 4) throw new RangeError("Expected concurrency between 1 and 4");
  if (!count(pageSize) || pageSize > 0xffffffff) throw new RangeError("Invalid pageSize");
  let failure;
  const check = () => {
    if (failure) throw failure;
    if (signal?.aborted) throw new OperationCancelledError("Listing cancelled", { status: 7, code: "cancelled" });
  };
  async function unique(list, max) {
    const ids = new Set();
    let pages = 0;
    const guarded = collection(async (args) => {
      check();
      if (++pages > 500) throw new WebAIProviderError("Exceeded 500 pages", { code: "page_limit" });
      const page = await list(args);
      check();
      return page;
    });
    return guarded.all({ limit: max, pageSize, predicate(item) {
      if (!item.id || ids.has(item.id)) return false;
      ids.add(item.id);
      return true;
    } });
  }
  check();
  if (limit === 0) return [];
  const normal = await unique(provider.chats.list, limit);
  if (!projectLimit || provider.client.hasCapability?.(capability) === false) return normal;
  const merged = new Map(normal.map((chat) => [chat.id, chat]));
  const projects = await unique(provider.projects.list, projectLimit);
  // Process a single batch at a time to bound temporary memory and preserve order.
  for (let start = 0; start < projects.length; start += concurrency) {
    const batch = projects.slice(start, start + concurrency);
    const pages = await Promise.allSettled(batch.map(async (project) => {
      try {
        return await unique((options) => project.listChats(options), limit);
      } catch (error) {
        failure ??= error;
        throw error;
      }
    }));
    check();
    for (const [i, page] of pages.entries()) {
      if (page.status === "rejected") throw page.reason;
      for (const chat of page.value) {
        const old = merged.get(chat.id);
        if (old?.projectId || (!old && merged.size >= limit)) continue;
        chat.projectId ||= batch[i].id;
        if (old) chat.raw = { ...old.raw, ...chat.raw };
        merged.set(chat.id, chat);
      }
    }
  }
  return [...merged.values()];
}

module.exports = { collection, allWithProjects, matcher, single, count };
