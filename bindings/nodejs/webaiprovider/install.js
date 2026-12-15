"use strict";

const { execFileSync, spawnSync } = require("node:child_process");
const { existsSync } = require("node:fs");
const path = require("node:path");

const pkgRoot = path.resolve(__dirname, "..", "..", "..");
const forceBuild =
  process.argv.includes("--build") ||
  process.env.npm_config_build_from_source === "true" ||
  process.env.WP_FORCE_BUILD === "1";

function canLoad(filePath) {
  if (!existsSync(filePath)) return false;
  try {
    require(filePath);
    return true;
  } catch {
    return false;
  }
}

if (!forceBuild) {
  const prebuilt = path.join(
    pkgRoot,
    "prebuilds",
    `${process.platform}-${process.arch}`,
    "webaiprovider_native.node"
  );
  const built = path.join(pkgRoot, "build", "Release", "webaiprovider_native.node");
  if (canLoad(prebuilt) || canLoad(built)) {
    process.exit(0);
  }
}

const staticLibName = process.platform === "win32" ? "webaiprovider.lib" : "libwebaiprovider.a";
const coreDirCandidates = [
  process.env.WP_CORE_LIB_DIR,
  path.join(pkgRoot, "build", "release"),
  path.join(pkgRoot, "build", "release", "Release"),
  path.join(pkgRoot, "build", "Release"),
].filter(Boolean);

const hasCoreLib = coreDirCandidates.some((dir) => existsSync(path.join(dir, staticLibName)));

if (!hasCoreLib) {
  const buildDir = path.join(pkgRoot, "build", "release");
  const cfgArgs = [
    "-S",
    pkgRoot,
    "-B",
    buildDir,
    "-DCMAKE_BUILD_TYPE=Release",
    "-DWP_BUILD_TESTS=OFF",
    "-DWP_BUILD_BENCHMARKS=OFF",
    "-DWP_BUILD_SHARED=OFF",
    "-DWP_BUILD_ADDONS=OFF",
    "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
    "-DWP_ALLOW_FETCH_DEPS=ON",
  ];
  if (process.env.CMAKE_PREFIX_PATH) {
    cfgArgs.push(`-DCMAKE_PREFIX_PATH=${process.env.CMAKE_PREFIX_PATH}`);
  }
  if (process.env.CMAKE_TOOLCHAIN_FILE) {
    cfgArgs.push(`-DCMAKE_TOOLCHAIN_FILE=${process.env.CMAKE_TOOLCHAIN_FILE}`);
  }
  if (process.env.VCPKG_TARGET_TRIPLET) {
    cfgArgs.push(`-DVCPKG_TARGET_TRIPLET=${process.env.VCPKG_TARGET_TRIPLET}`);
  }
  execFileSync("cmake", cfgArgs, { cwd: pkgRoot, stdio: "inherit" });
  execFileSync(
    "cmake",
    ["--build", buildDir, "--config", "Release", "--target", "webaiprovider_static", "--parallel"],
    { cwd: pkgRoot, stdio: "inherit" }
  );
}

const direct = spawnSync("node-gyp", ["configure", "build"], {
  cwd: pkgRoot,
  stdio: "inherit",
  shell: process.platform === "win32",
});
if (direct.status === 0) process.exit(0);
if (direct.error && direct.error.code === "ENOENT") {
  const npxRes = spawnSync(
    process.platform === "win32" ? "npx.cmd" : "npx",
    ["--yes", "node-gyp", "configure", "build"],
    { cwd: pkgRoot, stdio: "inherit", shell: process.platform === "win32" }
  );
  process.exit(npxRes.status ?? 1);
}
process.exit(direct.status ?? 1);
