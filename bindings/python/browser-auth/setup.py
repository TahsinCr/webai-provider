"""Build configuration for optional native C99 webaiprovider_browser_auth extension."""

from __future__ import annotations

import os
import sys
from pathlib import Path

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext

_PKG_DIR = Path(__file__).resolve().parent
_REPO_ROOT = _PKG_DIR.parent.parent.parent


def _lib_name(base: str) -> str:
    return f"{base}.lib" if sys.platform == "win32" else f"lib{base}.a"


def _find_lib_dir() -> Path | None:
    ba_name = _lib_name("webaiprovider_browser_auth")
    core_name = _lib_name("webaiprovider")
    candidates: list[Path] = []
    if env_dir := os.environ.get("WP_CORE_LIB_DIR"):
        candidates.append(Path(env_dir))
    candidates.extend([_REPO_ROOT / "build" / "release", _REPO_ROOT / "build" / "Release"])
    for cand in candidates:
        if (cand / ba_name).is_file() and (cand / core_name).is_file():
            return cand
    return None


class _BuildExt(build_ext):
    def build_extensions(self) -> None:
        compiler_type = getattr(self.compiler, "compiler_type", "")
        compile_args = (
            ["/O2", "/std:c11"]
            if compiler_type == "msvc"
            else ["-std=c99", "-O3", "-fvisibility=hidden"]
        )
        lib_dir = _find_lib_dir()
        ext = next(
            (e for e in self.extensions if e.name == "webaiprovider_browser_auth._native"), None
        )
        if ext is not None and lib_dir is not None:
            ba_lib = lib_dir / _lib_name("webaiprovider_browser_auth")
            core_lib = lib_dir / _lib_name("webaiprovider")
            ext.extra_objects = [*ext.extra_objects, str(ba_lib), str(core_lib)]
            if sys.platform == "win32":
                ext.libraries = [
                    *ext.libraries,
                    "sqlite3",
                    "crypt32",
                    "libcurl",
                    "lz4",
                    "yyjson",
                    "libcrypto",
                    "ws2_32",
                ]
            elif sys.platform == "darwin":
                ext.libraries = [
                    *ext.libraries,
                    "sqlite3",
                    "curl",
                    "lz4",
                    "yyjson",
                    "crypto",
                    "c++",
                    "pthread",
                ]
                ext.extra_link_args = [*ext.extra_link_args, "-framework", "Security"]
            else:
                ext.libraries = [
                    *ext.libraries,
                    "sqlite3",
                    "curl",
                    "lz4",
                    "yyjson",
                    "crypto",
                    "dl",
                    "stdc++",
                    "pthread",
                ]
        elif ext is not None:
            self.extensions = [e for e in self.extensions if e is not ext]

        for e in self.extensions:
            e.extra_compile_args = [*e.extra_compile_args, *compile_args]
        super().build_extensions()


_EXT = Extension(
    "webaiprovider_browser_auth._native",
    sources=["_native.c"],
    include_dirs=[str(_REPO_ROOT / "include")],
    define_macros=[("WP_STATIC", "1")],
    optional=True,
)

setup(
    packages=["webaiprovider_browser_auth"],
    package_dir={"webaiprovider_browser_auth": "."},
    ext_modules=[_EXT],
    cmdclass={"build_ext": _BuildExt},
)
