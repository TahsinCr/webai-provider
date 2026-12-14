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
  assert.equal(wp.abiVersion(), 1 << 16);
  assert.equal(wp.versionString(), "3.0.0");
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
      const client = new wp.Client(rt, acc, {
        originOverride: origin,
        allowPrivateIps: true,
        verifyTls: false,
      });
      await client.open();
      assert.equal(client.lifecycleState(), wp.LifecycleState.Open);
      assert.equal(client.provider(), pname);
      assert.match(await client.models.list(false), new RegExp(expectedModel));
      assert.match(await client.audio.limits(), new RegExp(pname));

      let out = "";
      let completed = false;
      for await (const ev of client.chats.stream("Hi")) {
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
        for await (const _ of client.chats.stream("hold-open", { cancelToken: parent })) break;
        await stopped;
        assert.equal(parent.isCancelled(), false);
      }
      await client.close();
      assert.equal(client.lifecycleState(), wp.LifecycleState.Closed);
    }

    const proxied = new wp.Client(rt, new wp.Account(rt, "chatgpt", cases[0][1]), {
      originOverride: "http://sdk.invalid",
      proxyUrl: origin,
    });
    await proxied.open();
    await proxied.close();

    // Callback error propagation check
    const acc = new wp.Account(rt, "gemini", { "__Secure-1PSID": "p", SID: "s" });
    const client = new wp.Client(rt, acc, {
      originOverride: origin,
      allowPrivateIps: true,
      verifyTls: false,
    });
    await client.open();
    for (const options of [{ chatId: 42 }, { model: {} }, { effort: 2 }, { temporary: "true" }, { tool: 1.5 }]) {
      await assert.rejects(client.chats.sendStream("Hi", () => {}, options), TypeError);
    }
    let calls = 0;
    await assert.rejects(client.chats.sendStream("Hi", () => {
      calls++;
      return false;
    }), wp.OperationCancelledError);
    assert.equal(calls, 1);
    await assert.rejects(
      client.chats.sendStream("Hi", () => {
        throw new Error("js callback error");
      }),
      /js callback error/
    );
    await client.close();
  } finally {
    await new Promise((resolve) => server.close(resolve));
  }
});
