// Synthetic inputs only. Run with node --expose-gc benchmarks/bench_sdk.mjs.
import assert from "node:assert/strict";
import wp from "../bindings/nodejs/webaiprovider/index.js";

if (!global.gc) throw new Error("Run with --expose-gc");
const events = Array.from({ length: 10_000 }, (_, index) => ({
  kind: wp.StreamEventKind.OutputDelta,
  text: "x",
  partId: String(index % 4),
  metadataJson: JSON.stringify({ conversation_id: "mock", index }),
}));
const provider = new wp.WebAIProvider({
  chats: {
    async sendStream(_, emit) {
      for (const event of events) emit(event);
    },
  },
});

const samples = [];
for (let batch = 0; batch < 9; batch++) {
  global.gc();
  const start = process.cpuUsage();
  for (let n = 0; n < 12; n++) {
    const response = await provider.chats.ask("fixture").wait();
    assert.equal(response.text.length, 10_003);
    assert.equal(response.events.length, 10_000);
    assert.equal(response.chatId, "mock");
  }
  const cpu = process.cpuUsage(start);
  if (batch >= 2) samples.push((cpu.user + cpu.system) / 1000);
}

const chat = provider.chats.chat("fixture");
function discard(count) {
  for (let n = 0; n < count; n++) chat.ask("draft-" + n);
}
discard(200);
global.gc();
const baseline = process.memoryUsage().heapUsed;
discard(10_000);
global.gc();
global.gc();
const retainedKiB = Math.round((process.memoryUsage().heapUsed - baseline) / 1024);
assert.equal(chat.responses.list().length, 0);
console.log({ medianCpuMs: samples.sort((a, b) => a - b)[3], retainedKiB });

// Hold a generator partway through one large synchronous batch.
const { streamEvents } = await import("../bindings/nodejs/webaiprovider/stream.js");
global.gc();
const streamBase = process.memoryUsage().heapUsed;
const iterator = streamEvents(async (emit) => {
  for (let n = 0; n < 50_000; n++) emit({ kind: 6, partId: "p" + n, text: "text" + n });
}, () => {});
for (let n = 0; n < 49_000; n++) assert.equal((await iterator.next()).value.text, "text" + n);
global.gc();
console.log({ pausedStreamKiB: Math.round((process.memoryUsage().heapUsed - streamBase) / 1024) });
await iterator.return();
