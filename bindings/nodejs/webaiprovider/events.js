"use strict";

const OperationState = Object.freeze({
  Pending: 0,
  Preparing: 1,
  Sending: 2,
  Streaming: 3,
  Completed: 4,
  Failed: 5,
  Cancelled: 6,
});

const StreamEventKind = Object.freeze({
  ThinkingBegin: 1,
  ThinkingDelta: 2,
  ThinkingReplace: 3,
  ThinkingEnd: 4,
  OutputBegin: 5,
  OutputDelta: 6,
  OutputReplace: 7,
  OutputEnd: 8,
  GenerationEnd: 9,
  VerificationBegin: 10,
  ResponsePartsResolved: 11,
  SourceDiscovered: 12,
  ArtifactDiscovered: 13,
  ResearchPlanReady: 14,
  ResearchProgress: 15,
  ToolEvent: 16,
  StatusTerminal: 17,
});

const ErrorPolicy = Object.freeze({
  ISOLATE: "isolate",
  RAISE: "raise",
});

const eventNames = new Map(
  Object.entries(StreamEventKind).map(([name, kind]) => [
    kind,
    name.replace(/([a-z])([A-Z])/g, "$1.$2").toLowerCase(),
  ])
);

// Lightweight flowevent-compatible EventBus with snapshot delivery, sync predicate
// checks, isolated/raising error policies, and one-shot subscriptions.
class EventBus {
  #handlers = new Set();
  #closed = false;
  #errorPolicy;

  constructor({ errorPolicy = ErrorPolicy.ISOLATE } = {}) {
    if (errorPolicy !== ErrorPolicy.ISOLATE && errorPolicy !== ErrorPolicy.RAISE) {
      throw new TypeError("Invalid errorPolicy; expected 'isolate' or 'raise'");
    }
    this.#errorPolicy = errorPolicy;
  }

  get errorPolicy() {
    return this.#errorPolicy;
  }

  subscribe(filterOrListener, maybeListener) {
    let filter = {};
    let listener = maybeListener;
    if (typeof filterOrListener === "function") {
      listener = filterOrListener;
    } else if (filterOrListener && typeof filterOrListener === "object") {
      filter = filterOrListener;
    } else if (filterOrListener != null) {
      throw new TypeError("Invalid event filter");
    }

    const { name, resourceId, predicate, onError } = filter;
    if (
      typeof listener !== "function" ||
      (predicate != null && typeof predicate !== "function") ||
      (onError != null && typeof onError !== "function")
    ) {
      throw new TypeError("Invalid event handler");
    }
    if (this.#closed) return () => false;

    const report = (error) => {
      try {
        Promise.resolve(onError?.(error)).catch(() => {});
      } catch {}
    };

    const handle = (event) => {
      if (
        (name != null && event.name !== name) ||
        (resourceId != null && event.resourceId !== resourceId)
      ) {
        return;
      }
      if (predicate) {
        const match = predicate(event);
        if (match?.then) {
          Promise.resolve(match).catch(() => {});
          const err = new TypeError("Event predicates must be synchronous");
          if (this.#errorPolicy === ErrorPolicy.RAISE) throw err;
          report(err);
          return;
        }
        if (!match) return;
      }
      try {
        const result = listener(event);
        if (result?.then) Promise.resolve(result).catch(report);
      } catch (error) {
        if (this.#errorPolicy === ErrorPolicy.RAISE) throw error;
        report(error);
      }
    };

    this.#handlers.add(handle);
    return () => this.#handlers.delete(handle);
  }

  once(filterOrListener, maybeListener) {
    let filter = {};
    let listener = maybeListener;
    if (typeof filterOrListener === "function") {
      listener = filterOrListener;
    } else if (filterOrListener && typeof filterOrListener === "object") {
      filter = filterOrListener;
    } else if (filterOrListener != null) {
      throw new TypeError("Invalid event filter");
    }
    if (typeof listener !== "function") {
      throw new TypeError("Invalid event handler");
    }
    let unsubscribe = () => false;
    let fired = false;
    unsubscribe = this.subscribe(filter, (event) => {
      if (fired) return;
      fired = true;
      unsubscribe();
      return listener(event);
    });
    return unsubscribe;
  }

  publish(name, resourceId = "", relatedId = null, stream = null, payload = null) {
    if (this.#closed || !this.#handlers.size) return;
    const envelope = Object.freeze({
      name,
      resourceId,
      relatedId,
      stream,
      payload,
      timestampMs: Date.now(),
    });
    for (const handle of [...this.#handlers]) handle(envelope);
  }

  subscriberCount() {
    return this.#handlers.size;
  }

  clear() {
    this.#handlers.clear();
  }

  close() {
    this.#closed = true;
    this.#handlers.clear();
  }
}

function route(provider, event, resourceId) {
  provider.emit("event", event);
  const name = eventNames.get(event.kind);
  if (name) provider.emit(name, event);
  provider.events.publish(name || "stream.unknown", resourceId, null, event);
}

function registerHook(hooks, hook) {
  if (!hook || typeof hook !== "object") throw new TypeError("Expected a hook object");
  hooks.add(hook);
  return () => hooks.delete(hook);
}

module.exports = {
  EventBus,
  ErrorPolicy,
  OperationState,
  StreamEventKind,
  registerHook,
  route,
};
