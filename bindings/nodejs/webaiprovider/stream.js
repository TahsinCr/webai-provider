"use strict";

function createEventQueue(onEvent = null) {
  let queue = [];
  let wake;
  let done = false;
  let failure = null;
  const notify = () => {
    wake?.();
    wake = undefined;
  };
  return {
    push(ev) {
      if (typeof onEvent === "function") onEvent(ev);
      queue.push(ev);
      notify();
    },
    finish(err = null) {
      if (err && !failure) failure = err;
      done = true;
      notify();
    },
    async *iterate(onAbortEarly, consumed) {
      try {
        while (!done || queue.length) {
          if (!queue.length) {
            await new Promise((resolve) => { wake = resolve; });
          }
          const batch = queue;
          queue = [];
          // Release each delivered payload even if a consumer pauses mid-batch.
          for (let i = 0; i < batch.length; i++) {
            const event = batch[i];
            batch[i] = undefined;
            consumed?.();
            yield event;
          }
        }
        if (failure) throw failure;
      } finally {
        if (!done && typeof onAbortEarly === "function") {
          await onAbortEarly();
        }
      }
    },
  };
}

// N-API callbacks cannot await consumers. Keep the queue lossless and cooperate
// with cancellation on early iterator return, including producer cleanup.
async function* streamEvents(send, cancel, consumed) {
  const queue = createEventQueue();
  const run = send(queue.push).then(() => queue.finish(), (error) => queue.finish(error));
  try {
    yield* queue.iterate(cancel, consumed);
  } finally {
    await run;
  }
}

// Async generators normally queue return() behind an outstanding next().
// Signal the child immediately, including through the provider wrapper.
const interrupt = Symbol("interrupt");
function reader(generate) {
  const iterator = generate((stop) => { iterator[interrupt] = stop; });
  for (const method of ["return", "throw"]) {
    const original = iterator[method].bind(iterator);
    iterator[method] = (value) => {
      iterator[interrupt]?.();
      return original(value);
    };
  }
  return iterator;
}

// A synchronous downlink has no replay queue. In particular it never waits
// for the caller to start reading while that caller is awaiting push/finish.
function audioSink(onEvent, cancel) {
  if (typeof onEvent !== "function") throw new TypeError("Callback delivery requires onEvent");
  let failure;
  return {
    push(event) {
      if (failure) return;
      try {
        const result = onEvent(event);
        if (result?.then) {
          Promise.resolve(result).catch(() => {});
          throw new TypeError("Callback delivery requires a synchronous onEvent");
        }
      } catch (error) {
        failure = { error };
        cancel();
      }
    },
    check() { if (failure) throw failure.error; },
    finish() {},
    iterate() { throw new TypeError("Callback delivery has no iterator or replay buffer"); },
  };
}

module.exports = { createEventQueue, streamEvents, reader, interrupt, audioSink };
