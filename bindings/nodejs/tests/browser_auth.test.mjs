import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { DatabaseSync } from "node:sqlite";
import test from "node:test";
import * as browserAuth from "../browser-auth/index.js";
import * as wp from "../webaiprovider/index.js";

function makeWsFrame(text) {
  const payload = Buffer.from(text, "utf8");
  const len = payload.length;
  const header =
    len < 126
      ? Buffer.from([0x81, len])
      : Buffer.from([0x81, 126, (len >> 8) & 0xff, len & 0xff]);
  return Buffer.concat([header, payload]);
}

test("Node-API browser-auth extracts Firefox SQLite cookies", async () => {
  assert.equal(browserAuth.abiVersion(), 1);
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "wp-node-ba-"));
  try {
    const dbPath = path.join(tmpDir, "cookies.sqlite");
    const db = new DatabaseSync(dbPath);
    db.exec(
      "CREATE TABLE moz_cookies(name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, isSecure INTEGER);"
    );
    db.exec(
      "INSERT INTO moz_cookies VALUES('__Secure-1PSID', 'gem-node-1', '.google.com', '/', 1893456000, 1);"
    );
    db.close();

    const cookies = await browserAuth.extractCookiesFromProfile("gemini", "firefox", dbPath);
    assert.equal(cookies.length, 1);
    assert.equal(cookies[0].name, "__Secure-1PSID");
    assert.equal(cookies[0].value, "gem-node-1");
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

test("Node-API browser-auth extracts cookies via loopback CDP WebSocket", async () => {
  const server = http.createServer((req, res) => {
    const { port } = server.address();
    if (req.url === "/json/version") {
      res.writeHead(200, { "Content-Type": "application/json", Connection: "close" });
      res.end(
        JSON.stringify({ webSocketDebuggerUrl: `ws://127.0.0.1:${port}/devtools/browser/1` })
      );
      return;
    }
    res.writeHead(404);
    res.end();
  });

  server.on("upgrade", (req, socket) => {
    const key = req.headers["sec-websocket-key"];
    const accept = crypto
      .createHash("sha1")
      .update(`${key}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
      .digest("base64");
    socket.write(
      "HTTP/1.1 101 Switching Protocols\r\n" +
        "Upgrade: websocket\r\n" +
        "Connection: Upgrade\r\n" +
        `Sec-WebSocket-Accept: ${accept}\r\n\r\n`
    );
    socket.on("end", () => socket.end());
    socket.once("data", () => {
      socket.write(
        makeWsFrame(
          JSON.stringify({
            id: 1,
            result: {
              cookies: [
                {
                  name: "sso",
                  value: "grok-cdp-node",
                  domain: ".grok.com",
                  path: "/",
                  expires: 1893456000,
                  secure: true,
                },
              ],
            },
          })
        )
      );
    });
  });

  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const { port } = server.address();
  try {
    const cookies = await browserAuth.cdpExtractCookies(
      "grok",
      `http://127.0.0.1:${port}`,
      5000
    );
    assert.equal(cookies.length, 1);
    assert.equal(cookies[0].name, "sso");
    assert.equal(cookies[0].value, "grok-cdp-node");

    const cdpAcc = await wp.Account.fromCdp("grok", `http://127.0.0.1:${port}`, { timeoutMs: 5000 });
    assert.equal(cdpAcc.provider, "grok");
    const cdpProvider = await wp.WebAIProvider.fromCdp("grok", `http://127.0.0.1:${port}`, {
      timeoutMs: 5000,
      open: false,
    });
    assert.equal(cdpProvider.provider(), "grok");
  } finally {
    server.closeAllConnections?.();
    await new Promise((resolve) => server.close(resolve));
  }
});

test("Node-API browser-auth loginInteractive & Account.fromLogin reject cleanly on missing browser", async () => {
  await assert.rejects(
    browserAuth.loginInteractive("chatgpt", {
      browserSelector: "nonexistent-browser-xyz",
      timeoutMs: 500,
      headless: true,
    })
  );
  await assert.rejects(
    wp.Account.fromLogin("chatgpt", {
      browser: "nonexistent-browser-xyz",
      timeoutMs: 500,
      headless: true,
    })
  );
  const profiles = await wp.Account.listProfiles("__nonexistent_wp_browser__");
  assert.ok(Array.isArray(profiles));
});
