#!/usr/bin/env node
/**
 * Stage 2 Node.js full-path parity runner against wp_replay_server (0 remote requests).
 */
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(__dirname, "../../..");

function parseArgs() {
  const out = { origin: "", provider: "chatgpt" };
  const argv = process.argv.slice(2);
  for (let i = 0; i < argv.length; i++) {
    if (argv[i] === "--origin" && i + 1 < argv.length) out.origin = argv[++i];
    else if (argv[i] === "--provider" && i + 1 < argv.length) out.provider = argv[++i];
  }
  return out;
}

function dummyCookies(provider) {
  switch (provider) {
    case "claude": return { sessionKey: "sk-ant-parity-dummy" };
    case "gemini": return { "__Secure-1PSID": "parity_dummy_psid" };
    case "grok": return { sso: "parity_dummy_sso" };
    default: return { "__Secure-next-auth.session-token": "parity_dummy_cookie" };
  }
}

async function main() {
  const args = parseArgs();
  if (!args.origin) {
    process.stderr.write("Usage: node node_parity.mjs --origin http://127.0.0.1:<port> [--provider chatgpt]\n");
    process.exit(2);
  }
  const { WebAIProvider, Capability, AudioFormat, StreamEventKind } = await import(path.join(root, "bindings/nodejs/webaiprovider/index.js"));
  const checks = [];
  let passed = 0;
  let failed = 0;
  const rec = (name, ok, t0, note = "") => {
    const ms = Date.now() - t0;
    if (ok) passed += 1;
    else failed += 1;
    checks.push(note ? { name, ok, ms, note } : { name, ok, ms });
  };

  const provider = WebAIProvider.create(args.provider, dummyCookies(args.provider), {
    originOverride: args.origin,
    allowPrivateIps: true,
    verifyTls: false,
  });

  const t0 = Date.now();
  try {
    await provider.open();
    rec("client.open", Boolean(provider.hasCapability(Capability.Chat)), t0);
  } catch (err) {
    rec("client.open", false, t0, String(err?.message ?? err));
    console.log(JSON.stringify({ binding: "node", provider: args.provider, passed, failed, checks }));
    process.exit(1);
  }

  const t1 = Date.now();
  try {
    const models = await provider.models.list({ forceRefresh: false });
    const count = Array.isArray(models) ? models.length : (models?.models?.length ?? models?.items?.length ?? 0);
    rec("models.list", count > 0 || Boolean(models), t1);
  } catch (err) {
    rec("models.list", false, t1, String(err?.message ?? err));
  }

  const t2 = Date.now();
  try {
    await provider.chats.list({ limit: 10 });
    rec("chats.list", true, t2);
  } catch (err) {
    rec("chats.list", false, t2, String(err?.message ?? err));
  }

  const t2p = Date.now();
  try {
    await provider.projects.list({ limit: 10 });
    rec("projects.list", true, t2p);
  } catch (err) {
    rec("projects.list", false, t2p, String(err?.message ?? err));
  }

  const t2a = Date.now();
  try {
    const lim = await provider.audio.limits();
    rec("audio.limits", Boolean(lim), t2a);
  } catch (err) {
    rec("audio.limits", false, t2a, String(err?.message ?? err));
  }

  const t2ai = Date.now();
  try {
    const wav = fs.readFileSync(path.join(root, "fixtures/audio/sample_en.wav"));
    const info = provider.audio.inspect(wav, { filename: "sample_en.wav", format: AudioFormat.Wav, sampleRateHz: 16000, channels: 1 });
    const raw = JSON.stringify(info).toLowerCase();
    const ok = raw.includes("wav");
    rec("audio.inspect", ok, t2ai, ok ? "" : raw);
  } catch (err) {
    rec("audio.inspect", false, t2ai, String(err?.message ?? err));
  }

  const t2av = Date.now();
  try {
    const wav = fs.readFileSync(path.join(root, "fixtures/audio/sample_en.wav"));
    const vinfo = provider.audio.validate(wav, { filename: "sample_en.wav", format: AudioFormat.Wav, sampleRateHz: 16000, channels: 1 });
    const raw = JSON.stringify(vinfo).toLowerCase();
    const ok = raw.includes("wav");
    rec("audio.validate", ok, t2av, ok ? "" : raw);
  } catch (err) {
    rec("audio.validate", false, t2av, String(err?.message ?? err));
  }

  const t2s = Date.now();
  try {
    let text = "";
    let done = false;
    for await (const ev of provider._client.chats.stream("parity stream", { temporary: true })) {
      if (ev?.kind === StreamEventKind.OutputDelta && ev.text) text += ev.text;
      else if (ev?.kind === StreamEventKind.GenerationEnd || ev?.kind === StreamEventKind.StatusTerminal) done = true;
    }
    rec("messages.send_stream", done && text.length > 0, t2s, done && text.length > 0 ? "" : "empty/incomplete stream");
  } catch (err) {
    rec("messages.send_stream", false, t2s, String(err?.message ?? err));
  }

  if (args.provider === "chatgpt") {
    const t3 = Date.now();
    try {
      const atts = await provider.projects.listAttachments("proj_fb");
      const raw = typeof atts === "string" ? atts : JSON.stringify(atts);
      const ok = raw.includes("file_fb_1");
      rec("projects.att_404_fallback", ok, t3, ok ? "" : "missing file_fb_1");
    } catch (err) {
      rec("projects.att_404_fallback", false, t3, String(err?.message ?? err));
    }
  }

  const t4 = Date.now();
  try {
    await provider.projects.get("fault_404");
    rec("errors.not_found", false, t4, "expected RemoteNotFound");
  } catch (err) {
    const msg = `${err?.name ?? ""} ${err?.message ?? ""}`.toLowerCase();
    const ok = msg.includes("not found") || msg.includes("notfound") || msg.includes("404");
    rec("errors.not_found", ok, t4, ok ? "" : msg);
  }

  const t5 = Date.now();
  try {
    await provider.projects.get("fault_501");
    rec("errors.unsupported_501", false, t5, "expected UnsupportedOperation");
  } catch (err) {
    const msg = `${err?.name ?? ""} ${err?.message ?? ""}`.toLowerCase();
    const ok = msg.includes("unsupported") || msg.includes("501");
    rec("errors.unsupported_501", ok, t5, ok ? "" : msg);
  }

  await provider.close();
  rec("client.close", true, Date.now());
  console.log(JSON.stringify({ binding: "node", provider: args.provider, passed, failed, checks }));
  process.exit(failed === 0 ? 0 : 1);
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
