"""Build configuration for optional native C99 webaiprovider_browser_auth extension."""

from __future__ import annotations

import os
import shutil
import sys
from pathlib import Path

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext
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
            ext.optional = False
            ext.extra_objects.extend([str(ba_lib), str(core_lib)])
            ext.depends.extend(ext.extra_objects)
            ext.libraries.append("sqlite3")
            if sys.platform == "win32":
                ext.libraries.extend(["crypt32", "libcurl", "lz4", "yyjson", "libcrypto", "ws2_32"])
            else:
                ext.libraries.extend(["curl", "lz4", "yyjson", "crypto"])
                if sys.platform == "darwin":
                    ext.libraries.extend(["c++", "pthread"])
                    ext.extra_link_args.extend(["-framework", "Security"])
                else:
                    ext.libraries.extend(["dl", "stdc++", "pthread"])
        elif ext is not None:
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

setup(ext_modules=[_EXT], cmdclass={"build_ext": _BuildExt, "sdist": _Sdist})
