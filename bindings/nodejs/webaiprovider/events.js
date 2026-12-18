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

const eventNames = new Map(Object.entries(StreamEventKind).map(([name, kind]) =>
  [kind, name.replace(/([a-z])([A-Z])/g, "$1.$2").toLowerCase()]));

// Scoped delivery is independent of EventEmitter's legacy listener contract.
// Take a snapshot before invoking user code so an unsubscribe can reenter safely.
class SDKEvents {
  #handlers = new Set();

  subscribe({ name, resourceId, predicate, onError } = {}, listener) {
    if (typeof listener !== "function" || (predicate != null && typeof predicate !== "function") ||
        (onError != null && typeof onError !== "function")) throw new TypeError("Invalid event handler");
    const report = (error) => {
      try { Promise.resolve(onError?.(error)).catch(() => {}); } catch {}
    };
    const handle = (event) => {
      if ((name != null && event.name !== name) ||
          (resourceId != null && event.resourceId !== resourceId)) return;
      try {
        if (predicate) {
          const match = predicate(event);
          if (match?.then) {
            Promise.resolve(match).catch(() => {});
            throw new TypeError("Event predicates must be synchronous");
          }
          if (!match) return;
        }
        const result = listener(event);
        if (result?.then) Promise.resolve(result).catch(report);
      } catch (error) { report(error); }
    };
    this.#handlers.add(handle);
    return () => this.#handlers.delete(handle);
  }

  publish(name, resourceId = "", relatedId = null, stream = null) {
    if (!this.#handlers.size) return;
    const event = Object.freeze({ name, resourceId, relatedId, stream });
    for (const handle of [...this.#handlers]) handle(event);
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

module.exports = { SDKEvents, OperationState, StreamEventKind, registerHook, route };
