"""Build configuration for optional native C99 Sentinel and libwebaiprovider extensions."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext

_REPO_ROOT = Path(__file__).resolve().parent


def _static_lib_name() -> str:
    return "webaiprovider.lib" if sys.platform == "win32" else "libwebaiprovider.a"


def _find_prebuilt_core_lib() -> Path | None:
    lib_name = _static_lib_name()
    candidates: list[Path] = []
    if env_dir := os.environ.get("WP_CORE_LIB_DIR"):
        candidates.append(Path(env_dir) / lib_name)
    candidates.extend(
        [
            _REPO_ROOT / "build" / "release" / lib_name,
            _REPO_ROOT / "build" / "Release" / lib_name,
        ]
    )
    for cand in candidates:
        if cand.is_file():
            return cand
    return None


def _build_static_core_with_cmake(build_temp: Path) -> Path | None:
    cmake_exe = shutil.which("cmake")
    if not cmake_exe or not (_REPO_ROOT / "CMakeLists.txt").is_file():
        return None
    build_dir = build_temp / "wp_core"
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
        "-DWP_BUILD_ADDONS=OFF",
        "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
    ]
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
                "webaiprovider_static",
            ],
            check=True,
        )
    except subprocess.SubprocessError:
        return None
    for cand in (build_dir / _static_lib_name(), build_dir / "Release" / _static_lib_name()):
        if cand.is_file():
            return cand
    return None


class _BuildExt(build_ext):
    """Apply compiler-appropriate optimization, visibility flags, and core static linking."""

    def build_extensions(self) -> None:
        if os.environ.get("WP_BUILD_NATIVE_CORE") == "0":
            self.extensions = [e for e in self.extensions if e.name != "webaiprovider._core"]

        compiler_type = getattr(self.compiler, "compiler_type", "")
        compile_args = (
            ["/O2", "/std:c11"]
            if compiler_type == "msvc"
            else ["-std=c99", "-O3", "-fvisibility=hidden"]
        )

        core_ext = next((e for e in self.extensions if e.name == "webaiprovider._core"), None)
        if core_ext is not None:
            static_lib = _find_prebuilt_core_lib() or _build_static_core_with_cmake(
                Path(self.build_temp)
            )
            if static_lib is None:
                self.extensions = [e for e in self.extensions if e is not core_ext]
            else:
                core_ext.extra_objects = [*core_ext.extra_objects, str(static_lib)]
                if sys.platform == "win32":
                    core_ext.libraries = [
                        *core_ext.libraries,
                        "libcurl",
                        "lz4",
                        "yyjson",
                        "libcrypto",
                        "ws2_32",
                    ]
                elif sys.platform == "darwin":
                    core_ext.libraries = [
                        *core_ext.libraries,
                        "curl",
                        "lz4",
                        "yyjson",
                        "crypto",
                        "c++",
                        "pthread",
                    ]
                else:
                    # Handle bundled yyjson static archive when built via FetchContent.
                    bundled_yyjson = list(static_lib.parent.glob("_deps/yyjson-build/libyyjson*.a"))
                    if bundled_yyjson:
                        core_ext.extra_objects = [*core_ext.extra_objects, str(bundled_yyjson[0])]
                        core_ext.libraries = [
                            *core_ext.libraries,
                            "curl",
                            "lz4",
                            "crypto",
                            "stdc++",
                            "pthread",
                        ]
                    else:
                        core_ext.libraries = [
                            *core_ext.libraries,
                            "curl",
                            "lz4",
                            "yyjson",
                            "crypto",
                            "stdc++",
                            "pthread",
                        ]

        for ext in self.extensions:
            ext.extra_compile_args = [*ext.extra_compile_args, *compile_args]
        super().build_extensions()


_SENTINEL_EXTENSION = Extension(
    "webaiprovider.providers.chatgpt.sentinel._native",
    sources=[
        "bindings/python/webaiprovider/providers/chatgpt/sentinel/_native.c",
        "src/core/sentinel/base64.c",
        "src/core/sentinel/clock.c",
        "src/core/sentinel/fnv1a.c",
        "src/core/sentinel/pow.c",
        "src/core/sentinel/xor.c",
    ],
    include_dirs=["src/core/sentinel"],
    define_macros=[("SENTINEL_STATIC", "1")],
    optional=True,
)

_CORE_EXTENSION = Extension(
    "webaiprovider._core",
    sources=["bindings/python/webaiprovider/_core.c"],
    include_dirs=["include"],
    define_macros=[("WP_STATIC", "1")],
    optional=True,
)

setup(
    ext_modules=[_SENTINEL_EXTENSION, _CORE_EXTENSION],
    cmdclass={"build_ext": _BuildExt},
)
