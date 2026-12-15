"use strict";

const { execFileSync, spawnSync } = require("node:child_process");
const { existsSync } = require("node:fs");
const path = require("node:path");

const pkgDir = __dirname;
const repoRoot = path.resolve(pkgDir, "..", "..", "..");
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
    pkgDir,
    "prebuilds",
    `${process.platform}-${process.arch}`,
    "webaiprovider_browser_auth_native.node"
  );
  const built = path.join(pkgDir, "build", "Release", "webaiprovider_browser_auth_native.node");
  if (canLoad(prebuilt) || canLoad(built)) {
    process.exit(0);
  }
}

const addonLib =
  process.platform === "win32" ? "webaiprovider_browser_auth.lib" : "libwebaiprovider_browser_auth.a";
const coreDirCandidates = [
  process.env.WP_CORE_LIB_DIR,
  path.join(repoRoot, "build", "release"),
  path.join(repoRoot, "build", "release", "Release"),
  path.join(repoRoot, "build", "Release"),
  path.join(pkgDir, "build", "cmake_core"),
].filter(Boolean);

const hasAddonLib = coreDirCandidates.some((dir) => existsSync(path.join(dir, addonLib)));
if (!hasAddonLib && existsSync(path.join(repoRoot, "CMakeLists.txt"))) {
  const buildDir = path.join(repoRoot, "build", "release");
  const cfgArgs = [
    "-S",
    repoRoot,
    "-B",
    buildDir,
    "-DCMAKE_BUILD_TYPE=Release",
    "-DWP_BUILD_TESTS=OFF",
    "-DWP_BUILD_BENCHMARKS=OFF",
    "-DWP_BUILD_SHARED=OFF",
    "-DWP_BUILD_ADDONS=ON",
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
  execFileSync("cmake", cfgArgs, { cwd: repoRoot, stdio: "inherit" });
  execFileSync(
    "cmake",
    [
      "--build",
      buildDir,
      "--config",
      "Release",
      "--target",
      "webaiprovider_browser_auth_static",
      "webaiprovider_static",
      "--parallel",
    ],
    { cwd: repoRoot, stdio: "inherit" }
  );
}

const direct = spawnSync("node-gyp", ["configure", "build"], {
  cwd: pkgDir,
  stdio: "inherit",
  shell: process.platform === "win32",
});
if (direct.status === 0) process.exit(0);
if (direct.error && direct.error.code === "ENOENT") {
  const npxRes = spawnSync(
    process.platform === "win32" ? "npx.cmd" : "npx",
    ["--yes", "node-gyp", "configure", "build"],
    { cwd: pkgDir, stdio: "inherit", shell: process.platform === "win32" }
  );
  process.exit(npxRes.status ?? 1);
}
process.exit(direct.status ?? 1);
