"use strict";

const { AsyncLocalStorage } = require("node:async_hooks");
const currentHook = new AsyncLocalStorage();

const { OperationState: State, StreamEventKind: Kind } = require("./events");
const { OperationCancelledError, StreamError } = require("./errors");

function cancelled() {
  return new OperationCancelledError("Message operation cancelled", {
    status: 7, code: "cancelled", fatal: false,
  });
}

class Message {
  static fromHistory(chat, raw) {
    if (!raw || typeof raw !== "object") return [];
    const messages = [];
    if (Array.isArray(raw)) {
      const turns = Array.isArray(raw[0]) ? raw[0] : [];
      for (let i = 0; i < turns.length; ++i) {
        const turn = turns[turns.length - i - 1];
        if (!Array.isArray(turn)) continue;
        const at = (v, ...path) => path.reduce((a, k) => Array.isArray(a) ? a[k] : undefined, v);
        const str = (v) => typeof v === "string" ? v : null;
        const id = str(at(turn, 0, 1)) ?? "turn-" + i;
        const user = str(at(turn, 2, 0, 0));
        const candidate = at(turn, 3, 0, 0);
        let answer = str(at(candidate, 1, 0));
        if (/^https?:\/\/googleusercontent\.com\/card_content\//.test(answer)) {
          answer = str(at(candidate, 22, 0)) ?? answer;
        }
        const thinking = str(at(candidate, 37, 0, 0))?.trim();
        if (user) messages.push(new Message(chat, user, id + ":user", "user", turn));
        if (thinking) messages.push(new Message(chat, thinking, id + ":model:thoughts", "assistant", turn, "analysis"));
        if (answer !== null || (!user && !thinking)) {
          messages.push(new Message(chat, answer ?? "", answer === null ? id : id + ":model", "assistant", turn, "final"));
        }
      }
      return messages;
    }
    const add = (entry, node) => {
      if (!entry || typeof entry !== "object") return;
      const id = node ? entry.id || node.id : entry.uuid || entry.responseId || entry.id;
      if (!id || !["number", "string"].includes(typeof id)) return;
      const sender = String(entry.author?.role || entry.sender || entry.role || "").toLowerCase();
      if (node && sender !== "user" && sender !== "assistant") return;
      const role = sender === "human" || sender === "user" ? "user" : "assistant";
      const parts = entry.content?.parts ?? entry.content;
      const text = Array.isArray(parts)
        ? parts.map((p) => typeof p === "string" ? p : p?.text).filter((s) => typeof s === "string").join("\n")
        : "";
      const fallback = [entry.text, entry.message, entry.content].find((s) => typeof s === "string");
      messages.push(new Message(chat, text || fallback || "", String(id), role, entry));
    };
    if (raw.mapping && typeof raw.mapping === "object") {
      const seen = new Set();
      const nodes = [];
      let id = raw.current_node;
      while (typeof id === "string" && Object.hasOwn(raw.mapping, id) && !seen.has(id)) {
        seen.add(id);
        const node = raw.mapping[id];
        if (!node || typeof node !== "object") break;
        nodes.push(node);
        id = node.parent;
      }
      for (const node of nodes.length ? nodes.reverse() : Object.values(raw.mapping)) add(node?.message, node);
    } else {
      const entries = [raw.chat_messages, raw.messages, raw.responses].find((a) => Array.isArray(a) && a.length);
      for (const entry of entries || []) add(entry);
    }
    return messages;
  }

  constructor(chat, text, id = null, role = "user", raw = null, channel = raw?.content?.channel) {
    this.channel = typeof channel === "string" ? channel : null;
    this.role = role;
    this.raw = raw;
    this.chat = chat;
    this.text = text;
    this.id = id;
    this.response = null;
  }

  get attachments() {
    const items = this.raw?.attachments?.length ? this.raw.attachments : this.raw?.files;
    return Array.isArray(items) ? items.filter((v) => v && typeof v === "object").map((raw) => ({
      id: String(raw.id || raw.file_id || ""), name: String(raw.file_name || raw.name || "file"),
      mimeType: String(raw.file_type || raw.mime_type || ""), raw,
    })) : [];
  }

  get sources() { return this.response?.sources ?? []; }
  get artifacts() { return this.response?.artifacts ?? []; }

  edit(text, options) {
    return this.chat.responses.edit(this, text, options);
  }

  retry(options) {
    return this.chat.responses.retry(this, options);
  }
}

// Every observer reads the same history. Only explicit operation cancellation
// terminates the producer, so closing one iterator cannot strand other waiters.
class MessageOperation {
  #controller = new AbortController();
  #events = [];
  #observers = new Set();
  #state = State.Pending;
  #hooks = [];
  #hookErrors = [];
  #processed = 0;
  #draining = null;
  #active;
  #preparing;
  #result;
  #resolve;
  #reject;
  #run;
  #signal;
  #abort = () => this.cancel();

  constructor(message, signal, onSuccess, active, run, options = {}) {
    this.context = {
      name: "chat.send", resourceId: message.chat.id, metadata: Object.create(null),
      get prompt() { return message.text; },
      set prompt(value) {
        if (typeof value !== "string") throw new TypeError("Expected a prompt string");
        message.text = value;
      },
      model: options.model, effort: options.effort,
    };
    this.#hooks.push(...(message.chat._provider?._hooks || []), ...(message.chat._hooks || []));
    this.message = message;
    this.#signal = signal;
    this.#active = active;
    this.#run = run;
    this.#result = new Promise((resolve, reject) => {
      this.#resolve = resolve;
      this.#reject = reject;
    });
    // Keep completed responses without retaining abandoned drafts or failed sends.
    this.#result.then(onSuccess, () => {});
  }

  get state() { return this.#state; }
  get response() { return this.message.response; }
  get done() { return this.#state >= State.Completed; }

  addHook(hook) {
    if (this.state !== State.Pending) throw new Error("Register hooks before starting");
    if (!hook || typeof hook !== "object") throw new TypeError("Expected a hook object");
    this.#hooks.push(hook);
    return this;
  }

  get hookErrors() { return this.#hookErrors.slice(); }

  async #invoke(stage, value) {
    for (const hook of this.#hooks) {
      const interruptible = stage === "before" || stage === "onEvent";
      const signal = this.#controller.signal;
      if (interruptible && signal.aborted) break;
      const context = { operation: this };
      let detach;
      try {
        if (!hook[stage]) continue;
        const work = currentHook.run(context, () => hook[stage](value, this.context));
        let result;
        if (interruptible && work?.then) {
          const aborted = new Promise((resolve) => {
            detach = () => signal.removeEventListener("abort", resolve);
            if (signal.aborted) resolve();
            else signal.addEventListener("abort", resolve, { once: true });
          });
          result = await Promise.race([work, aborted]);
        } else result = await work;
        if (stage === "before" && !signal.aborted && result?.name === "chat.send" && result !== this.context) {
          // Keep the resource and cancellation handle bound to the original send.
          const { prompt, model, effort, metadata } = result;
          if (typeof prompt !== "string" || (model != null && typeof model !== "string") ||
              (effort != null && typeof effort !== "string") || !metadata || typeof metadata !== "object") {
            throw new TypeError("Invalid replacement send context");
          }
          this.context.prompt = prompt;
          this.context.model = model;
          this.context.effort = effort;
          this.context.metadata = metadata;
        }
      } catch (error) {
        if (stage === "before") throw error;
        this.#hookErrors.push(error);
      } finally {
        context.operation = null;
        detach?.();
      }
    }
  }

  // One cursor over retained history avoids a separate promise chain for every delta.
  #drain() {
    if (!this.#hooks.length || this.#draining) return;
    this.#draining = Promise.resolve().then(async () => {
      while (this.#processed < this.#events.length) {
        await this.#invoke("onEvent", this.#events[this.#processed++]);
      }
      this.#draining = null;
    });
  }

  async #finalize(state, value) {
    if (this.#preparing) await this.#preparing.catch(() => {});
    if (this.#draining) await this.#draining;
    const stage = state === State.Completed ? "onSuccess" : state === State.Cancelled ? "onCancelled" : "onError";
    await this.#invoke(stage, value);
    await this.#invoke("onFinally", state);
    this.#hooks = [];
  }

  #notify() {
    for (const listener of this.#observers) listener();
  }

  #finish(state, value) {
    if (this.done) return;
    this.#state = state;
    this.#signal?.removeEventListener?.("abort", this.#abort);
    this.#signal = null;
    this.#run = null;
    this.#active.delete(this);
    this.#active = null;
    if (state === State.Completed) {
      this.message.response = value;
      if (value.userMessageId) this.message.id = value.userMessageId;
      if (!this.message.chat.id && value.chat) this.message.chat = value.chat;
    }
    const terminal = state === State.Completed ? "completed" : state === State.Cancelled ? "cancelled" : "failed";
    this.message.chat._provider?.events?.publish("chat.send." + terminal, this.message.chat.id);
    const settle = () => {
      if (state === State.Completed) this.#resolve(value);
      else this.#reject(value);
      this.#notify();
    };
    if (this.#hooks.length) this.#finalize(state, value).then(settle, this.#reject);
    else settle();
  }

  #begin() {
    if (this.#state !== State.Pending) return;
    if (this.#signal?.aborted) return this.cancel();
    this.#active.add(this);
    this.#state = State.Preparing;
    try {
      this.#signal?.addEventListener("abort", this.#abort, { once: true });
      if (this.#hooks.length) {
        this.#preparing = Promise.resolve().then(() => this.#invoke("before", this.message));
        this.#preparing.then(() => this.#dispatch(), (error) => this.#fail(error));
      } else this.#dispatch();
    } catch (error) {
      this.#fail(error);
    }
  }

  #dispatch() {
    if (this.done) return;
    this.#state = State.Sending;
    this.message.chat._provider?.events?.publish("chat.send.started", this.message.chat.id);
    if (this.done) return;
    try {
      const work = this.#run(this.#controller.signal, this.#events, this.context, (ev) => {
        if (this.done) return false;
        this.#state = State.Streaming;
        this.#events.push(ev);
        this.#drain();
        this.#notify();
        return true;
      });
      Promise.resolve(work).then(async (response) => {
        if (this.#draining) await this.#draining;
        if (this.done) return;
        const end = this.#events.at(-1);
        if (end?.kind === Kind.StatusTerminal && end.operationState === State.Cancelled) {
          this.cancel();
        } else if (end?.kind === Kind.StatusTerminal && end.operationState === State.Failed) {
          this.#finish(State.Failed, new StreamError(end.text || "Stream failed", { status: 102, code: "stream_error" }));
        } else {
          this.#finish(State.Completed, response);
        }
      }, (error) => this.#fail(error));
    } catch (error) {
      this.#fail(error);
    }
  }

  #fail(error) {
    this.#finish(error instanceof OperationCancelledError ? State.Cancelled : State.Failed, error);
  }

  start() {
    if (currentHook.getStore()?.operation === this) return Promise.reject(new Error("Cannot wait inside an operation hook"));
    this.#begin();
    return this.#result;
  }

  wait() { return this.start(); }

  cancel() {
    if (this.done) return;
    this.#finish(State.Cancelled, cancelled());
    this.#controller.abort();
  }

  // A timeout or signal here detaches this observer only.
  #observe(kind, { after = -1, timeoutMs, signal } = {}) {
    if (currentHook.getStore()?.operation === this) throw new Error("Cannot wait inside an operation hook");
    if (!Number.isSafeInteger(after) || after < -1) throw new RangeError("Invalid event offset");
    if (timeoutMs != null && (!Number.isFinite(timeoutMs) || timeoutMs < 0 || timeoutMs > 2147483647)) {
      throw new RangeError("Invalid timeoutMs");
    }
    if (signal && (typeof signal.addEventListener !== "function" || typeof signal.removeEventListener !== "function")) {
      throw new TypeError("Expected an AbortSignal");
    }
    if (signal?.aborted) return Promise.reject(cancelled());
    this.#begin();
    if (signal?.aborted) return Promise.reject(cancelled());
    return new Promise((resolve, reject) => {
      let index = after + 1;
      let timer;
      const cleanup = () => {
        clearTimeout(timer);
        this.#observers.delete(check);
        signal?.removeEventListener("abort", abort);
      };
      const abort = () => { cleanup(); reject(cancelled()); };
      const check = () => {
        while (index < this.#events.length) {
          const ev = this.#events[index++];
          if (kind == null || ev.kind === kind) {
            cleanup();
            resolve(ev);
            return;
          }
        }
        if (this.done) {
          cleanup();
          this.#result.then(() => resolve(null), reject);
        }
      };
      if (timeoutMs != null) timer = setTimeout(() => {
        cleanup();
        reject(new DOMException("Event deadline exceeded", "TimeoutError"));
      }, timeoutMs);
      signal?.addEventListener("abort", abort, { once: true });
      this.#observers.add(check);
      check();
    });
  }

  async waitFor(kind, options) { return this.#observe(kind, options); }

  async *stream({ signal } = {}) {
    let after = -1;
    for (;;) {
      const ev = await this.#observe(null, { after, signal });
      if (ev == null) return;
      after++;
      yield ev;
    }
  }

  [Symbol.asyncIterator]() { return this.stream(); }
  async [Symbol.asyncDispose]() { this.cancel(); }
}

module.exports = { MessageOperation, Message };
