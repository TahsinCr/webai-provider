import assert from "node:assert/strict";
import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import test from "node:test";
import { createRequire } from "node:module";
import * as esm from "../webaiprovider/index.js";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const wp = require("../webaiprovider/index.js");

const FIXTURES_DIR = path.resolve(
  path.dirname(fileURLToPath(import.meta.url)),
  "..",
  "..",
  "..",
  "fixtures",
  "providers"
);

test("Node-API primitives, decoders, compression, and cookie policies", () => {
  for (const name of Object.keys(wp)) assert.equal(esm[name], wp[name], name);
  assert.equal(wp.abiVersion(), 3 << 16);
  assert.equal(wp.Capability.TemporaryMultiTurn, 23);
  assert.equal(wp.TranscriptionEventKind.ServerStopRequested, 9);
  assert.equal(wp.TranscriptionEventKind.SessionExpired, 10);
  assert.equal(wp.TranscriptionEventKind.Disconnected, 11);
  assert.equal(wp.versionString(), "3.3.0");
  assert.equal(wp.sentinelFnv1aUtf8("seed-🚀"), "91c6ee9b");
  assert.equal(wp.parseRetryAfterMs("4.25"), 4250);
  assert.equal(wp.parseRetryAfterMs("invalid"), null);

  const policy = wp.cookiePolicyInfo("gemini");
  assert.equal(policy.origin, "https://gemini.google.com");
  assert.equal(
    wp.cookiePolicyValidate("gemini", { __Secure_1PSID: "x", "__Secure-1PSID": "p", SID: "s" }),
    true
  );

  const compressed = wp.lz4Compress(Buffer.from("hello-lz4-".repeat(16)));
  assert.equal(wp.lz4Decompress(compressed, 4096).toString(), "hello-lz4-".repeat(16));

  const parent = new wp.CancelToken();
  const child = parent.child();
  assert.equal(child.isCancelled(), false);
  parent.cancel();
  assert.equal(child.isCancelled(), true);

  const sse = new wp.SseDecoder();
  assert.deepEqual(sse.feed(Buffer.from("\ufeffevent: delta\r"), false), []);
  const frames = sse.feed(Buffer.from("\ndata: hello\n\n"), true);
  assert.equal(frames.length, 1);
  assert.equal(frames[0].event, "delta");
  assert.equal(frames[0].data, "hello");

  const jspbRaw = fs.readFileSync(path.join(FIXTURES_DIR, "gemini_stream.jspb"));
  const jspb = new wp.JspbDecoder({ prefix: ")]}'\n\n", lengthIncludesSeparator: true });
  const pkts = jspb.feed(jspbRaw, true);
  assert.equal(pkts.length, 2);
});

test("Node.js async Client works end-to-end across all 4 providers via loopback server", { timeout: 10000 }, async () => {
  const fixtures = {
    chatgpt: fs.readFileSync(path.join(FIXTURES_DIR, "chatgpt_stream.sse")),
    claude: fs.readFileSync(path.join(FIXTURES_DIR, "claude_stream.sse")),
    gemini: fs.readFileSync(path.join(FIXTURES_DIR, "gemini_stream.jspb")),
    grok: fs.readFileSync(path.join(FIXTURES_DIR, "grok_stream.ndjson")),
  };
  const claudeOrg = "11111111-1111-1111-1111-111111111111";

  let disconnected;
  const stopped = new Promise((resolve) => { disconnected = resolve; });
  const server = http.createServer((req, res) => {
    const chunks = [];
    req.on("data", (c) => chunks.push(c));
    req.on("end", () => {
      if (req.method === "GET" && (req.url === "/api/auth/session" || req.url === "http://sdk.invalid/api/auth/session")) {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end('{"accessToken":"tok-js"}');
      } else if (req.method === "POST" && req.url === "/backend-api/sentinel/chat-requirements/prepare") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end('{"prepare_token":"prep-node-1","proofofwork":{"required":false},"turnstile":{"required":false}}');
      } else if (req.method === "GET" && req.url === "/backend-api/models") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end('{"models":[{"slug":"gpt-5"}]}');
      } else if (req.method === "POST" && req.url === "/backend-api/f/conversation") {
        res.writeHead(200, { "Content-Type": "text/event-stream" });
        if (Buffer.concat(chunks).includes("hold-open")) {
          res.on("close", disconnected);
          res.write(fixtures.chatgpt.subarray(0, fixtures.chatgpt.indexOf("data: [DONE]")));
        } else {
          res.end(fixtures.chatgpt);
        }
      } else if (req.method === "GET" && req.url === "/api/bootstrap") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(
          JSON.stringify({
            account: { memberships: [{ organization: { uuid: claudeOrg, capabilities: ["chat"] } }] },
          })
        );
      } else if (
        req.method === "GET" &&
        req.url === `/api/organizations/${claudeOrg}/model_selector/chat`
      ) {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end('{"models":[{"id":"claude-sonnet-4-6"}]}');
      } else if (
        req.method === "POST" &&
        req.url === `/api/organizations/${claudeOrg}/chat_conversations`
      ) {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end('{"uuid":"cl-js-1"}');
      } else if (req.method === "POST" && req.url.endsWith("/completion")) {
        res.writeHead(200, { "Content-Type": "text/event-stream" });
        res.end(fixtures.claude);
      } else if (req.method === "GET" && req.url === "/app") {
        res.writeHead(200, { "Content-Type": "text/html" });
        res.end('"SNlM0e":"tok-js","cfb2h":"bl-js","FdrFJe":"0"');
      } else if (req.method === "POST" && req.url.includes("/StreamGenerate")) {
        res.writeHead(200, { "Content-Type": "text/plain" });
        res.end(fixtures.gemini);
      } else if (req.method === "GET" && req.url === "/rest/user-settings") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end("{}");
      } else if (req.method === "POST" && req.url === "/rest/modes") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({
          defaultModeId: "fast",
          modes: [{ id: "fast", title: "Fast", modelMode: "MODEL_MODE_FAST", availability: { available: {} } }],
        }));
      } else if (req.method === "POST" && req.url === "/rest/models") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({
          models: [{ modelId: "grok-3", modelMode: "MODEL_MODE_FAST", name: "Grok 3" }],
        }));
      } else if (req.method === "POST" && req.url === "/rest/app-chat/conversations/new") {
        res.writeHead(200, { "Content-Type": "application/x-ndjson" });
        res.end(fixtures.grok);
      } else {
        res.writeHead(404);
        res.end();
      }
    });
  });

  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const { port } = server.address();
  const origin = `http://127.0.0.1:${port}`;

  try {
    const rt = new wp.Runtime();
    const cases = [
      ["chatgpt", { "__Secure-next-auth.session-token": "t", "oai-did": "d" }, "gpt-5", "Hello native world!"],
      ["claude", { sessionKey: "sk-ant-sid01-js" }, "claude-sonnet-4-6", "Hi from Claude!"],
      ["gemini", { "__Secure-1PSID": "p", SID: "s" }, "gemini-2.5-flash", "Hello Gemini!"],
      ["grok", { sso: "sso-v", "sso-rw": "rw-v" }, "grok-3", "Answer!"],
    ];

    for (const [pname, cookies, expectedModel, expectedText] of cases) {
      const acc = new wp.Account(rt, pname, cookies);
      assert.equal(acc.provider, pname);
      assert.ok(acc.id);
      assert.match(acc.sessionFingerprint(), /^[0-9a-f]{64}$/);
      const provider = wp.WebAIProvider.create(pname, acc, {
        runtime: rt,
        originOverride: origin,
        allowPrivateIps: true,
        verifyTls: false,
      });
      await provider.open();
      assert.equal(provider.lifecycleState(), wp.LifecycleState.Open);
      assert.equal(provider.provider(), pname);
      assert.match(JSON.stringify(await provider.models.list(false)), new RegExp(expectedModel));
      assert.equal((await provider.audio.limits()).provider, pname);

      let out = "";
      let completed = false;
      for await (const ev of provider.chats.stream("Hi")) {
        if (ev.kind === wp.StreamEventKind.OutputDelta) out += ev.text;
        if (
          ev.kind === wp.StreamEventKind.StatusTerminal &&
          ev.operationState === wp.OperationState.Completed
        ) {
          completed = true;
        }
      }
      assert.equal(out, expectedText);
      assert.equal(completed, true);
      if (pname === "chatgpt") {
        const parent = new wp.CancelToken();
        for await (const _ of provider.chats.stream("hold-open", { cancelToken: parent })) break;
        await stopped;
        assert.equal(parent.isCancelled(), false);
      }
      await provider.close();
      assert.equal(provider.lifecycleState(), wp.LifecycleState.Closed);
    }

    const proxied = wp.ChatGPTWebAIProvider.create(new wp.Account(rt, "chatgpt", cases[0][1]), {
      runtime: rt,
      originOverride: "http://sdk.invalid",
      proxyUrl: origin,
    });
    await proxied.open();
    await proxied.close();

    // Callback error propagation check
    const acc = new wp.Account(rt, "gemini", { "__Secure-1PSID": "p", SID: "s" });
    const provider = wp.GeminiWebAIProvider.create(acc, {
      runtime: rt,
      originOverride: origin,
      allowPrivateIps: true,
      verifyTls: false,
    });
    await provider.open();
    for (const options of [{ chatId: 42 }, { model: {} }, { effort: 2 }, { temporary: "true" }, { tool: 1.5 }]) {
      await assert.rejects(provider._client.chats.sendStream("Hi", () => {}, options), TypeError);
    }
    let calls = 0;
    await assert.rejects(provider._client.chats.sendStream("Hi", () => {
      calls++;
      return false;
    }), wp.OperationCancelledError);
    assert.equal(calls, 1);
    await assert.rejects(
      provider._client.chats.sendStream("Hi", () => {
        throw new Error("js callback error");
      }),
      /js callback error/
    );
    await provider.close();
  } finally {
    await new Promise((resolve) => server.close(resolve));
  }
});


test("High-level WebAIProvider, Chat/Project/ModelCatalog, AbortSignal, events, and CredentialStores", async () => {
  const os = await import("node:os");

  // 1. CredentialStore (Memory + File)
  const mem = new wp.MemoryCredentialStore();
  await mem.save({
    provider: "chatgpt",
    id: "acc-1",
    name: "Work",
    cookies: { "__Secure-next-auth.session-token": "tok-mem" },
  });
  const loadedMem = await mem.load("chatgpt", "acc-1");
  assert.equal(loadedMem.cookies["__Secure-next-auth.session-token"], "tok-mem");
  const accFromMem = await wp.Account.fromStore(mem, "chatgpt", "acc-1");
  assert.equal(accFromMem.id, "acc-1");
  assert.equal(accFromMem.provider, "chatgpt");
  const provFromMem = await wp.WebAIProvider.fromStore(mem, "chatgpt", "acc-1", { open: false });
  assert.equal(provFromMem.account.id, "acc-1");
  await assert.rejects(wp.Account.fromStore(mem, "chatgpt", "missing"), wp.ProfileSessionNotFoundError);
  const directCookieAcc = wp.Account.fromCookies("claude", [{ name: "sessionKey", value: "sk-1" }]);
  assert.equal(directCookieAcc.provider, "claude");
  assert.equal((await mem.list("chatgpt")).length, 1);
  assert.equal(await mem.delete("chatgpt", "acc-1"), true);

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "wp-node-store-"));
  const storePath = path.join(tmpDir, "creds.json");
  const fstore = new wp.FileCredentialStore(storePath);
  await fstore.save({
    provider: "claude",
    id: "acc-2",
    name: "Personal",
    cookies: { sessionKey: "sk-ant-1" },
  });
  if (process.platform !== "win32") {
    assert.equal(fs.statSync(storePath).mode & 0o777, 0o600);
  }
  assert.equal((await fstore.load("claude", "acc-2")).cookies.sessionKey, "sk-ant-1");
  assert.equal(await fstore.delete("claude", "acc-2"), true);
  fs.rmSync(tmpDir, { recursive: true, force: true });

  // 2. High-level WebAIProvider end-to-end
  const projectCreateBodies = [];
  const sseFixture = fs.readFileSync(path.join(FIXTURES_DIR, "chatgpt_stream.sse"));
  const server = http.createServer((req, res) => {
    const chunks = [];
    req.on("data", (c) => chunks.push(c));
    req.on("end", () => {
      if (req.method === "GET" && req.url === "/api/auth/session") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ accessToken: "tok-node-hl", user: { email: "node@example.com" } }));
      } else if (req.method === "POST" && req.url === "/backend-api/sentinel/chat-requirements/prepare") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ prepare_token: "prep-node-2", proofofwork: { required: false }, turnstile: { required: false } }));
      } else if (req.method === "GET" && req.url === "/backend-api/models") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ models: [{ slug: "gpt-5", title: "GPT-5" }] }));
      } else if (req.method === "GET" && req.url === "/backend-api/conversation/c-1") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ id: "c-1", title: "Prepared Node Chat" }));
      } else if (req.method === "GET" && req.url.startsWith("/backend-api/conversations")) {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ items: [{ id: "c-1", title: "Node Chat" }] }));
      } else if (req.method === "POST" && req.url === "/backend-api/f/conversation") {
        res.writeHead(200, { "Content-Type": "text/event-stream" });
        res.end(sseFixture);
      } else if (req.method === "PATCH" && req.url === "/backend-api/conversation/c-1") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ success: true }));
      } else if (req.method === "POST" && req.url === "/backend-api/projects") {
        projectCreateBodies.push(Buffer.concat(chunks).toString("utf8"));
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ resource: { id: "p-1", name: "Node Proj", instructions: "Be fast" } }));
      } else if (req.method === "GET" && req.url.startsWith("/backend-api/gizmos/p-1/conversations")) {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ items: [{ id: "c-1", title: "Proj Chat" }] }));
      } else if (req.method === "GET" && req.url === "/backend-api/gizmos/p-1") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ id: "p-1", name: "Node Proj", instructions: "Be fast" }));
      } else if (req.method === "PATCH" && req.url === "/backend-api/projects/p-1") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ id: "p-1", name: "Updated Proj", instructions: "Be fast" }));
      } else if (req.method === "POST" && req.url === "/backend-api/projects/p-1/files") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ id: "att-1", name: "readme.md", mime_type: "text/markdown" }));
      } else if (req.method === "GET" && req.url === "/backend-api/gizmos/p-1/files") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end(JSON.stringify({ files: [{ id: "att-1", name: "readme.md", mime_type: "text/markdown" }] }));
      } else if (req.method === "DELETE" && req.url === "/backend-api/projects/p-1/files/att-1") {
        res.writeHead(204);
        res.end();
      } else if (req.method === "DELETE" && req.url === "/backend-api/gizmos/p-1") {
        res.writeHead(204);
        res.end();
      } else if (req.method === "GET" && req.url === "/backend-api/files/f-1/download") {
        res.writeHead(200, { "Content-Type": "text/plain" });
        res.end("node-download-ok");
      } else {
        res.writeHead(404);
        res.end("{}");
      }
    });
  });
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const { port } = server.address();
  const origin = `http://127.0.0.1:${port}`;

  try {
    const provider = wp.WebAIProvider.create(
      "chatgpt",
      { "__Secure-next-auth.session-token": "tok", "oai-did": "did-1" },
      { originOverride: origin, allowPrivateIps: true, verifyTls: false }
    );
    const lifecycleEvents = [];
    provider.on("open", () => lifecycleEvents.push("open"));
    provider.on("send", () => lifecycleEvents.push("send"));
    provider.on("close", () => lifecycleEvents.push("close"));

    await provider.open();
    assert.deepEqual(lifecycleEvents, ["open"]);

    // verifyAccount, SentinelRuntime, enums
    const accInfo = await provider.verifyAccount();
    assert.equal(accInfo.user.email, "node@example.com");
    const srt = new wp.SentinelRuntime();
    const reqTok = srt.buildRequirementToken("free", "chatgpt-send", "Mozilla/5.0");
    assert.ok(reqTok.startsWith("gAAAAAC"));
    const bundle = srt.solveChallenge(
      { prepare_token: "prep-node", proofofwork: { required: false }, turnstile: { required: false } },
      "Mozilla/5.0",
      reqTok
    );
    assert.equal(bundle.prepare_token, "prep-node");
    srt.clear();

    // Typed ModelCatalog & AudioLimits & Project options
    const catalog = await provider.models.catalog();
    assert.equal(catalog.find("gpt-5").title, "GPT-5");
    const projOpts = await provider.projects.options();
    assert.equal(typeof projOpts, "object");
    const audio = await provider.audio.limits();
    assert.equal(audio.provider, "chatgpt");
    assert.ok(audio.defaultSampleRate > 0);
    assert.equal(wp.AudioFormat.Pcm16, 1);
    assert.equal(wp.TranscriptionEventKind.Done, 6);
    assert.equal(wp.ResearchStatus.Completed, 4);

    // Typed Response from send() + AbortSignal pre-aborted check
    const resp = await provider.chats.send("Hello Node", {
      model: "gpt-5",
      tool: wp.ToolKind.WebSearch,
      toolTimeoutMs: 5000,
    });
    assert.equal(resp.text, "Hello native world!");
    assert.equal(resp.thinking, "Let me inspect the query.");
    assert.ok(resp.timing.totalMs >= 0);

    const ac = new AbortController();
    ac.abort();
    await assert.rejects(
      provider.chats.send("Should cancel", { signal: ac.signal }),
      wp.OperationCancelledError
    );

    // Typed Chat + prepare + edit + retry + moveToProject + download
    const preparedChat = await provider.chats.prepare("c-1");
    assert.equal(preparedChat.id, "c-1");
    const page = await provider.chats.list();
    assert.equal(page.items[0].id, "c-1");
    const chat = page.items[0];
    const edited = await chat.edit("m-1", "Edited text");
    assert.equal(edited.text, "Hello native world!");
    const retried = await chat.retry("m-2");
    assert.equal(retried.text, "Hello native world!");
    const dl = await chat.download("/backend-api/files/f-1/download");
    assert.equal(dl.bytes.toString("utf8"), "node-download-ok");
    assert.ok(dl.mimeType.includes("text/plain"));

    // Typed Project CRUD + memoryShare + listChats + attachments
    const proj = await provider.projects.create("Node Proj", "Be fast", { memoryShare: false });
    assert.equal(proj.id, "p-1");
    assert.match(projectCreateBodies[0], /"memory_scope"\s*:\s*"project_only"/);
    assert.equal((await provider.projects.get("p-1")).name, "Node Proj");
    const pChats = await proj.listChats();
    assert.equal(pChats.items[0].id, "c-1");
    await proj.update({ name: "Updated Proj" });
    assert.equal(proj.name, "Updated Proj");
    await chat.moveToProject("p-1");
    const att = await proj.attachments.upload("readme.md", "# Hi", "text/markdown");
    assert.equal(att.id, "att-1");
    assert.equal((await proj.attachments.list()).length, 1);
    await proj.attachments.delete("att-1");
    await proj.delete();

    await provider[Symbol.asyncDispose]();
    assert.equal(provider.lifecycleState(), wp.LifecycleState.Closed);
    assert.ok(lifecycleEvents.includes("send"));
    assert.ok(lifecycleEvents.includes("close"));
  } finally {
    await new Promise((resolve) => server.close(resolve));
  }
});

test("Phase 4C-2: no legacy Client, static provider catalogs, EventBus, Audio.inspect, and A2 zero-thread concurrency", async () => {
  assert.equal(wp.Client, undefined);

  // Concrete provider subclasses & static model catalogs
  assert.equal(wp.ChatGPTModels.all().length, 21);
  assert.equal(wp.ClaudeModels.all().length, 16);
  assert.equal(wp.GeminiModels.all().length, 3);
  assert.equal(wp.GrokModels.all().length, 4);
  const sel = wp.ChatGPTModels.GPT_6_THINKING.select(wp.ChatGPTModels.GPT_6_THINKING.efforts[1]);
  assert.deepEqual(sel, { model: "gpt-6-thinking", effort: "extended" });
  assert.ok(wp.WebAIProvider.create("chatgpt", { "__Secure-next-auth.session-token": "t", "oai-did": "d" }) instanceof wp.ChatGPTWebAIProvider);
  assert.ok(wp.WebAIProvider.create("claude", { sessionKey: "sk-ant-1" }) instanceof wp.ClaudeWebAIProvider);
  assert.ok(wp.WebAIProvider.create("gemini", { "__Secure-1PSID": "p", SID: "s" }) instanceof wp.GeminiWebAIProvider);
  assert.ok(wp.WebAIProvider.create("grok", { sso: "s", "sso-rw": "r" }) instanceof wp.GrokWebAIProvider);

  // EventBus isolate/raise/once/clear/close
  const bus = new wp.EventBus();
  const seen = [];
  const off = bus.subscribe({ name: "ping" }, (ev) => seen.push(ev.payload));
  bus.once({ name: "ping" }, (ev) => seen.push(`once:${ev.payload}`));
  bus.subscribe({ name: "ping" }, () => { throw new Error("isolated"); });
  assert.equal(bus.subscriberCount(), 3);
  bus.publish("ping", "r1", null, null, 1);
  bus.publish("ping", "r1", null, null, 2);
  assert.deepEqual(seen, [1, "once:1", 2]);
  off();
  bus.clear();
  assert.equal(bus.subscriberCount(), 0);
  bus.close();
  assert.equal(bus.subscribe(() => {})(), false);

  const strictBus = new wp.EventBus({ errorPolicy: wp.ErrorPolicy.RAISE });
  strictBus.subscribe(() => { throw new Error("boom"); });
  assert.throws(() => strictBus.publish("x"), /boom/);

  // Audio.inspect backed by C99 wp_audio_inspect
  const p = wp.ChatGPTWebAIProvider.create({ "__Secure-next-auth.session-token": "t", "oai-did": "d" });
  const info = p.audio.inspect(Buffer.alloc(3200), { filename: "clip.pcm", format: "pcm16", sampleRateHz: 16000, channels: 1 });
  assert.equal(info.sample_rate_hz, 16000);
  assert.equal(info.channels, 1);

  // A2 zero-thread concurrency proof (64 concurrent chats.list() calls on libuv loop)
  const server = http.createServer((req, res) => {
    req.resume();
    req.on("end", () => {
      if (req.url === "/api/auth/session") {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end('{"accessToken":"tok"}');
      } else if (req.url.startsWith("/backend-api/conversations")) {
        setTimeout(() => {
          res.writeHead(200, { "Content-Type": "application/json" });
          res.end('{"items":[{"id":"c1","title":"Chat 1"}]}');
        }, 40);
      } else {
        res.writeHead(404);
        res.end("{}");
      }
    });
  });
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const origin = `http://127.0.0.1:${server.address().port}`;
  try {
    const prov = await wp.ChatGPTWebAIProvider.open(
      { "__Secure-next-auth.session-token": "t", "oai-did": "d" },
      { originOverride: origin, allowPrivateIps: true, verifyTls: false }
    );
    const readThreads = () => {
      const status = fs.readFileSync("/proc/self/status", "utf8");
      return Number(status.match(/^Threads:\s+(\d+)/m)[1]);
    };
    const baseline = process.platform === "linux" ? readThreads() : 0;
    let peak = baseline;
    const sampler = process.platform === "linux"
      ? setInterval(() => { peak = Math.max(peak, readThreads()); }, 5)
      : null;
    const pages = await Promise.all(Array.from({ length: 64 }, () => prov.chats.list({ limit: 10 })));
    if (sampler) clearInterval(sampler);
    assert.equal(pages.length, 64);
    assert.equal(pages[0].items[0].id, "c1");
    if (process.platform === "linux") {
      assert.equal(peak - baseline, 0, `expected 0 extra OS threads, baseline=${baseline} peak=${peak}`);
    }
    await prov.close();
  } finally {
    await new Promise((resolve) => server.close(resolve));
  }
});
