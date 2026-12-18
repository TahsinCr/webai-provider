#!/usr/bin/env python3
"""Stage self-contained Rust crates with C/C++ sources for crates.io packaging."""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RUST_DIR = ROOT / "bindings" / "rust"
DEFAULT_OUT = ROOT / "dist" / "crates"


def _copy_tree(src: Path, dst: Path, *, ignore: object = None) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst, ignore=ignore)


def _stage_common_vendor(vendor_dir: Path, *, include_browser_auth: bool) -> None:
    vendor_dir.mkdir(parents=True, exist_ok=True)
    for filename in ("CMakeLists.txt",):
        shutil.copy2(ROOT / filename, vendor_dir / filename)
    _copy_tree(ROOT / "cmake", vendor_dir / "cmake")
    _copy_tree(ROOT / "include", vendor_dir / "include")
    src_ignore = None if include_browser_auth else shutil.ignore_patterns("browser_auth.cpp")
    _copy_tree(ROOT / "src", vendor_dir / "src", ignore=src_ignore)


def _patch_cargo_toml(cargo_toml: Path, *, strip_workspace: bool = False) -> None:
    text = cargo_toml.read_text(encoding="utf-8")
    if 'readme = "README.md"' not in text:
        text = text.replace('build = "build.rs"', 'readme = "README.md"\nbuild = "build.rs"', 1)
    if strip_workspace:
        text = text.replace('path = "../webaiprovider", ', "")
    if "[workspace]" not in text:
        text = text.rstrip() + "\n\n[workspace]\n"
    cargo_toml.write_text(text, encoding="utf-8")


def stage_crates(out_dir: Path) -> tuple[Path, Path]:
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    core_stage = out_dir / "webai-provider"
    _copy_tree(RUST_DIR / "webaiprovider", core_stage)
    for root_file in ("README.md", "LICENSE", "COPYRIGHT"):
        shutil.copy2(ROOT / root_file, core_stage / root_file)
    _stage_common_vendor(core_stage / "vendor", include_browser_auth=False)
    _patch_cargo_toml(core_stage / "Cargo.toml")

    auth_stage = out_dir / "webai-provider-browser-auth"
    _copy_tree(RUST_DIR / "browser-auth", auth_stage)
    for root_file in ("README.md", "LICENSE", "COPYRIGHT"):
        shutil.copy2(ROOT / root_file, auth_stage / root_file)
    _stage_common_vendor(auth_stage / "vendor", include_browser_auth=True)
    _patch_cargo_toml(auth_stage / "Cargo.toml", strip_workspace=True)

    return core_stage, auth_stage


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--package", action="store_true", help="Run cargo package in staged crates")
    parser.add_argument(
        "--verify",
        action="store_true",
        help="Verify staged core crate builds cleanly via CMake without WP_CORE_LIB_DIR",
    )
    parser.add_argument(
        "--require-auth-package",
        action="store_true",
        help="Fail if webai-provider-browser-auth cannot resolve webai-provider from crates.io yet",
    )
    args = parser.parse_args()

    core_stage, auth_stage = stage_crates(args.out_dir)
    print(f"Staged Rust crates under {args.out_dir}")

    if args.package:
        cmd_core = [
            "cargo",
            "package",
            "--manifest-path",
            str(core_stage / "Cargo.toml"),
            "--allow-dirty",
        ]
        if not args.verify:
            cmd_core.append("--no-verify")
        subprocess.run(cmd_core, check=True)
        auth_res = subprocess.run(
            [
                "cargo",
                "package",
                "--manifest-path",
                str(auth_stage / "Cargo.toml"),
                "--allow-dirty",
                "--no-verify",
            ],
            check=args.require_auth_package,
        )
        if auth_res.returncode != 0:
            print(
                "Note: skipped packaging webai-provider-browser-auth until webai-provider is published on crates.io."
            )
        else:
            print("Created both .crate archives successfully.")

    return 0


if __name__ == "__main__":
    sys.exit(main())
