// Assemble a host-only tarball in a disposable package directory. The normal
// npm pack and multi-platform CI workflow keep their existing source fallback.
import { execFileSync } from "node:child_process";
import { createRequire } from "node:module";
import { copyFileSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../", import.meta.url));
const dest = resolve(process.argv[2] || "target/npm-local");
const manifest = JSON.parse(readFileSync(join(root, "package.json"), "utf8"));
const binary = join(root, "build", "Release", "webaiprovider_native.node");
const addon = createRequire(import.meta.url)(binary);
const abiHeader = readFileSync(join(root, "include", "webaiprovider", "abi.h"), "utf8");
const abiParts = ["MAJOR", "MINOR", "PATCH"].map(part => {
  const match = abiHeader.match(new RegExp("^#define WP_ABI_VERSION_" + part + " ([0-9]+)u$", "m"));
  if (!match) throw new Error("Missing native ABI " + part + " in abi.h");
  return Number(match[1]);
});
const expectedAbi = (abiParts[0] << 16) | (abiParts[1] << 8) | abiParts[2];
if (addon.versionString() !== manifest.version || addon.abiVersion() !== expectedAbi ||
    typeof addon.streamAckBatch !== "function") {
  throw new Error("Rebuild the matching Node addon before packing");
}
const npm = process.env.npm_execpath;
if (!npm) throw new Error("Run npm run pack:local from the repository root");
function pack(cwd, ...args) {
  const output = execFileSync(process.execPath,
    [npm, "pack", "--offline", "--ignore-scripts", "--json", ...args], { cwd, encoding: "utf8" });
  const data = JSON.parse(output);
  return Array.isArray(data) ? data[0] : data[manifest.name];
}
const host = process.platform + "-" + process.arch;
const stage = mkdtempSync(join(tmpdir(), "webai-node-"));
try {
  for (const { path } of pack(root, "--dry-run").files) {
    if (path === "package.json" || path.startsWith("prebuilds/")) continue;
    const to = join(stage, path);
    mkdirSync(dirname(to), { recursive: true });
    copyFileSync(join(root, path), to);
  }
  const target = join(stage, "prebuilds", host);
  mkdirSync(target, { recursive: true });
  copyFileSync(binary, join(target, basename(binary)));
  // This artifact is self-contained on the matching host. It needs no npm
  // lifecycle scripts, including npm's implicit node-gyp install action.
  Object.assign(manifest, {
    private: true, os: [process.platform], cpu: [process.arch], gypfile: false,
    scripts: { build: manifest.scripts.build },
  });
  writeFileSync(join(stage, "package.json"), JSON.stringify(manifest, null, 2) + "\n");
  const packed = pack(stage);
  if (!packed.files.some(f => f.path === "prebuilds/" + host + "/" + basename(binary))) {
    throw new Error("Missing prebuilt binary");
  }
  mkdirSync(dest, { recursive: true });
  const output = join(dest, manifest.name + "-" + manifest.version + "-" + host + ".tgz");
  copyFileSync(join(stage, packed.filename), output);
  console.log(output);
} finally {
  rmSync(stage, { recursive: true, force: true });
}
