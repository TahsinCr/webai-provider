"""Build configuration for optional native C99 webaiprovider_browser_auth extension."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext
from setuptools.command.build_py import build_py
from setuptools.command.sdist import sdist

_PKG_DIR = Path(__file__).resolve().parent
_REPO_ROOT = _PKG_DIR.parent.parent.parent
_INCLUDE = (_PKG_DIR if (_PKG_DIR / "include").is_dir() else _REPO_ROOT) / "include"


class _Sdist(sdist):
    def make_release_tree(self, base_dir, files):
        super().make_release_tree(base_dir, files)
        target = Path(base_dir) / "include" / "webaiprovider"
        target.mkdir(parents=True, exist_ok=True)
        for header in (_INCLUDE / "webaiprovider").glob("*.h"):
            shutil.copyfile(header, target / header.name)


def _lib_name(base: str) -> str:
    return f"{base}.lib" if sys.platform == "win32" else f"lib{base}.a"


def _find_lib_dir() -> Path | None:
    ba_name = _lib_name("webaiprovider_browser_auth")
    core_name = _lib_name("webaiprovider")
    candidates: list[Path] = []
    if env_dir := os.environ.get("WP_CORE_LIB_DIR"):
        candidates.append(Path(env_dir))
    candidates.extend(
        [
            _REPO_ROOT / "build" / "release",
            _REPO_ROOT / "build" / "release" / "Release",
            _REPO_ROOT / "build" / "Release",
        ]
    )
    for cand in candidates:
        if (cand / ba_name).is_file() and (cand / core_name).is_file():
            return cand
    return None


def _build_static_libs_with_cmake(build_temp: Path) -> Path | None:
    cmake_exe = shutil.which("cmake")
    if not cmake_exe or not (_REPO_ROOT / "CMakeLists.txt").is_file():
        return None
    build_dir = build_temp / "wp_browser_auth"
    build_dir.mkdir(parents=True, exist_ok=True)
    cfg_cmd = [
        cmake_exe,
        "-S",
        str(_REPO_ROOT),
        "-B",
        str(build_dir),
        "-DCMAKE_BUILD_TYPE=Release",
        "-DWP_BUILD_TESTS=OFF",
        "-DWP_BUILD_BENCHMARKS=OFF",
        "-DWP_BUILD_SHARED=OFF",
        "-DWP_BUILD_ADDONS=ON",
        "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
    ]
    if prefix_path := os.environ.get("CMAKE_PREFIX_PATH"):
        cfg_cmd.append(f"-DCMAKE_PREFIX_PATH={prefix_path}")
    if toolchain := os.environ.get("CMAKE_TOOLCHAIN_FILE"):
        cfg_cmd.append(f"-DCMAKE_TOOLCHAIN_FILE={toolchain}")
    if triplet := os.environ.get("VCPKG_TARGET_TRIPLET"):
        cfg_cmd.append(f"-DVCPKG_TARGET_TRIPLET={triplet}")
    if os.environ.get("WP_ALLOW_FETCH_DEPS") == "1":
        cfg_cmd.append("-DWP_ALLOW_FETCH_DEPS=ON")
    try:
        subprocess.run(cfg_cmd, check=True)
        subprocess.run(
            [
                cmake_exe,
                "--build",
                str(build_dir),
                "--config",
                "Release",
                "--target",
                "webaiprovider_browser_auth_static",
                "webaiprovider_static",
            ],
            check=True,
        )
    except subprocess.SubprocessError:
        return None
    ba_name = _lib_name("webaiprovider_browser_auth")
    core_name = _lib_name("webaiprovider")
    for cand in (build_dir, build_dir / "Release"):
        if (cand / ba_name).is_file() and (cand / core_name).is_file():
            return cand
    return None


def _find_bundled_yyjson(lib_dir: Path) -> Path | None:
    base = lib_dir.parent if lib_dir.name == "Release" else lib_dir
    patterns = (
        ["_deps/yyjson-build/Release/yyjson.lib", "_deps/yyjson-build/yyjson.lib"]
        if sys.platform == "win32"
        else ["_deps/yyjson-build/libyyjson*.a"]
    )
    for root in (lib_dir, base):
        for pat in patterns:
            found = next(root.glob(pat), None)
            if found is not None:
                return found
    return None


class _BuildPy(build_py):
    def find_package_modules(self, package, package_dir):
        modules = super().find_package_modules(package, package_dir)
        return [(pkg, mod, file) for pkg, mod, file in modules if mod != "setup"]


class _BuildExt(build_ext):
    def build_extensions(self) -> None:
        compiler_type = getattr(self.compiler, "compiler_type", "")
        compile_args = (
            ["/O2", "/std:c11"]
            if compiler_type == "msvc"
            else ["-std=c99", "-O3", "-fvisibility=hidden"]
        )
        lib_dir = _find_lib_dir() or _build_static_libs_with_cmake(Path(self.build_temp))
        ext = next(
            (e for e in self.extensions if e.name == "webaiprovider_browser_auth._native"), None
        )
        if ext is not None and lib_dir is not None:
            if extra_inc := os.environ.get("WP_EXTRA_INCLUDE_DIRS"):
                ext.include_dirs = [
                    *ext.include_dirs,
                    *[p for p in extra_inc.split(os.pathsep) if p],
                ]
            if extra_lib := os.environ.get("WP_EXTRA_LIB_DIRS"):
                ext.library_dirs = [
                    *ext.library_dirs,
                    *[p for p in extra_lib.split(os.pathsep) if p],
                ]
            ba_lib = lib_dir / _lib_name("webaiprovider_browser_auth")
            core_lib = lib_dir / _lib_name("webaiprovider")
            ext.optional = False
            ext.extra_objects.extend([str(ba_lib), str(core_lib)])
            bundled_yyjson = _find_bundled_yyjson(lib_dir)
            if sys.platform == "win32":
                ext.define_macros = [*ext.define_macros, ("CURL_STATICLIB", "1")]
                if bundled_yyjson is not None:
                    ext.extra_objects.append(str(bundled_yyjson))
                else:
                    ext.libraries.append("yyjson")
                ext.libraries.extend(
                    [
                        "sqlite3",
                        "libcurl",
                        "lz4",
                        "libcrypto",
                        "ws2_32",
                        "wldap32",
                        "crypt32",
                        "secur32",
                        "advapi32",
                        "user32",
                        "normaliz",
                        "iphlpapi",
                        "bcrypt",
                    ]
                )
                extra_lib_dirs = [
                    Path(p) for p in os.environ.get("WP_EXTRA_LIB_DIRS", "").split(os.pathsep) if p
                ]
                for opt in (
                    "libssl",
                    "libzs",
                    "zlib",
                    "zstd",
                    "nghttp2",
                    "brotlidec",
                    "brotlicommon",
                ):
                    if any((d / f"{opt}.lib").is_file() for d in extra_lib_dirs):
                        ext.libraries.append(opt)
            else:
                ext.libraries.extend(["sqlite3", "curl", "lz4"])
                if bundled_yyjson is not None:
                    ext.extra_objects.append(str(bundled_yyjson))
                else:
                    ext.libraries.append("yyjson")
                ext.libraries.append("crypto")
                if sys.platform == "darwin":
                    ext.libraries.extend(["c++", "pthread"])
                    ext.extra_link_args.extend(["-framework", "Security"])
                else:
                    ext.libraries.extend(["dl", "stdc++", "pthread"])
            ext.depends.extend(ext.extra_objects)
        elif ext is not None:
            if os.environ.get("WP_REQUIRE_NATIVE") == "1":
                raise RuntimeError(
                    "WP_REQUIRE_NATIVE=1 is set but libwebaiprovider_browser_auth could not be built or located."
                )
            self.extensions = [e for e in self.extensions if e is not ext]

        for e in self.extensions:
            e.extra_compile_args = [*e.extra_compile_args, *compile_args]
        super().build_extensions()


_EXT = Extension(
    "webaiprovider_browser_auth._native",
    sources=["_native.c"],
    include_dirs=[str(_INCLUDE)],
    define_macros=[("WP_STATIC", "1")],
    optional=True,
)

setup(
    ext_modules=[_EXT],
    cmdclass={"build_py": _BuildPy, "build_ext": _BuildExt, "sdist": _Sdist},
)
