// Run only inside an isolated copy built with stream_fixture.c.
import assert from "node:assert/strict";
import test from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { readFile } from "node:fs/promises";
import wp from "../webaiprovider/index.js";

assert.equal(wp.versionString(), "offline-stream-fixture", "use run-stream-fixture.sh");

function client() {
  // Opaque placeholders. The fixture discards both handles before dereferencing.
  const placeholder = new wp.CancelToken();
  return new wp.Client(placeholder, placeholder);
}

test("slow reader receives 50k ordered events", { timeout: 20000 }, async () => {
  const api = new wp.WebAIProvider(client());
  const start = process.cpuUsage();
  global.gc();
  const before = process.memoryUsage().heapUsed;
  let count = 0;
  for await (const event of api.chats.stream("volume")) {
    assert.equal(Number(event.text.slice(0, 8)), count++);
    if (count === 1) {
      await delay(700);
      global.gc();
      console.log("paused heap delta KiB", Math.round((process.memoryUsage().heapUsed - before) / 1024));
    }
    if (!(count % 1000)) await delay(1);
  }
  assert.equal(count, 50000);
  console.log("CPU us", process.cpuUsage(start));
});

test("blocked readers leave libuv available and return cancels their producers", { timeout: 5000 }, async () => {
  const api = client();
  const readers = Array.from({ length: 6 }, () => api.chats.stream("blocked"));
  await Promise.all(readers.map((it) => it.next()));
  await delay(20);
  await readFile(new URL(import.meta.url));
  await Promise.all(readers.map((it) => it.return()));
});

test("parent cancellation, signal and close interrupt a full window", { timeout: 5000 }, async () => {
  for (const mode of ["parent", "signal", "close"]) {
    const api = client();
    const cancelToken = new wp.CancelToken();
    const controller = new AbortController();
    const it = api.chats.stream("blocked", { cancelToken, signal: controller.signal });
    await it.next();
    await delay(20);
    if (mode === "parent") cancelToken.cancel();
    if (mode === "signal") controller.abort();
    if (mode === "close") await api.close();
    await delay(40);
    let count = 0;
    await assert.rejects(async () => {
      for await (const ev of it) assert.equal(Number(ev.text.slice(0, 8)), ++count);
    }, wp.OperationCancelledError);
    assert.ok(count <= 64);
  }
});

test("error follows already accepted events", async () => {
  let count = 0;
  await assert.rejects(async () => {
    for await (const event of client().chats.stream("fail")) {
      assert.equal(Number(event.text.slice(0, 8)), count++);
    }
  }, wp.StreamError);
  assert.equal(count, 257);
});

test("terminating a worker with a full window releases native resources", { timeout: 3000 }, async () => {
  const { Worker } = await import("node:worker_threads");
  const { fileURLToPath } = await import("node:url");
  const worker = new Worker(`
    const wp = require(require("node:worker_threads").workerData);
    const placeholder = new wp.CancelToken();
    const stream = new wp.Client(placeholder, placeholder).chats.stream("blocked");
    stream.next().then(() => require("node:worker_threads").parentPort.postMessage(true));
  `, { eval: true, workerData: fileURLToPath(new URL("../webaiprovider/index.js", import.meta.url)) });
  await new Promise((resolve, reject) => worker.once("message", resolve).once("error", reject));
  await delay(25);
  await worker.terminate();
});

test("return interrupts a pending first read through both API layers", { timeout: 2000 }, async () => {
  for (const api of [client(), new wp.WebAIProvider(client())]) {
    const it = api.chats.stream("stall");
    const pending = assert.rejects(it.next(), wp.OperationCancelledError);
    await delay(10);
    await it.return();
    await pending;
  }
});

test("batch transcription honors the window, callback, cancellation and terminal error", { timeout: 5000 }, async () => {
  const api = new wp.WebAIProvider(client());
  let delivered = 0;
  let count = 0;
  const stream = api.audio.transcribeStream(Buffer.of(0), {}, { onEvent() { delivered++; } });
  while (true) {
    const { value, done } = await stream.next();
    if (done) {
      assert.equal(value.text, "");
      break;
    }
    assert.equal(Number(value.text), count++);
    if (count === 1) {
      await delay(40);
      assert.ok(delivered <= 64);
    }
  }
  assert.equal(count, 10000);
  const early = api.audio.transcribeStream(Buffer.of(0));
  await early.next();
  await early.return();
  count = 0;
  await assert.rejects(async () => {
    for await (const event of api.audio.transcribeStream(Buffer.of(1))) {
      assert.equal(Number(event.text), count++);
    }
  }, wp.StreamError);
  assert.equal(count, 257);
  const failure = api.audio.transcribeStream(Buffer.of(0), {}, { onEvent() { throw new Error("audio callback"); } });
  await assert.rejects(failure.next(), /audio callback/);
});

test("duplex audio preserves write-finish-read and callback-only drains without replay", { timeout: 7000 }, async () => {
  const api = new wp.WebAIProvider(client());
  for (const delivery of [undefined, "callback"]) {
    let count = 0;
    global.gc();
    const heap = process.memoryUsage().heapUsed;
    const start = process.cpuUsage();
    const stream = await api.audio.openStream({}, { delivery, onEvent(event) {
      assert.equal(Number(event.text), count++);
    } });
    await stream.push(Buffer.alloc(20000));
    await stream.push(Buffer.alloc(20000));
    const result = await stream.finish();
    const cpu = process.cpuUsage(start);
    assert.equal(result.text, "");
    assert.equal(count, 40043);
    global.gc();
    console.log("duplex", delivery || "legacy", "heap KiB",
      Math.round((process.memoryUsage().heapUsed - heap) / 1024), "CPU us", cpu.user + cpu.system);
    if (delivery === "callback") {
      assert.throws(() => stream[Symbol.asyncIterator](), /no iterator/);
    } else {
      let read = 0;
      for await (const event of stream) assert.equal(Number(event.text), read++);
      assert.equal(read, count);
    }
  }
});

test("callback-only audio rejects async handlers, surfaces errors and honours cancellation", { timeout: 4000 }, async () => {
  const api = client();
  await assert.rejects(api.audio.openStream({}, { delivery: "callback" }), /requires onEvent/);
  for (const [onEvent, expected] of [
    [() => { throw new Error("sink failed"); }, /sink failed/],
    [async () => {}, /synchronous/],
  ]) {
    const stream = await api.audio.openStream({}, { delivery: "callback", onEvent });
    try { await assert.rejects(stream.push(Buffer.alloc(1024)), expected); }
    finally { await stream.cancel(); }
  }
  const parent = new wp.CancelToken();
  let count = 0;
  const stream = await api.audio.openStream({}, {
    delivery: "callback", cancelToken: parent,
    onEvent(event) {
      assert.equal(Number(event.text), count++);
      if (count === 10) parent.cancel();
    },
  });
  await assert.rejects(stream.push(Buffer.alloc(10000)), wp.OperationCancelledError);
  await stream.cancel();
  const accepted = count;
  await delay(10);
  assert.equal(count, accepted);
  assert.ok(count >= 10 && count < 10000);
});
