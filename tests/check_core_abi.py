"""Linux x86-64 ABI snapshot and independent C/Rust layout probes (offline)."""

import difflib
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SYS = ROOT / "bindings/rust/webaiprovider/sys.rs"


def output(*args):
    return subprocess.check_output(args, text=True)


def compare(name, expected, actual):
    if expected != actual:
        diff = difflib.unified_diff(expected.splitlines(True), actual.splitlines(True))
        raise SystemExit(name + " mismatch\n" + "".join(diff))


C_ONLY = {
    "wp_owned_kv_list_t": "items count backing_ alloc_ctx_ free_fn_",
    "wp_http_request_t": "struct_size method url headers cookies body timeout_ms check_status",
    "wp_http_response_t": "struct_size status_code body headers",
    "wp_http_head_t": "struct_size status_code headers",
    "wp_transport_vtable_t": "struct_size ctx request_buffered request_stream destroy_ctx",
    "wp_sentinel_pow_result_t": "struct_size solved nonce elapsed_ms token",
}


def layouts(directory):
    c = ['#include "webaiprovider/webaiprovider.h"', "#include <stdio.h>", "int main(void) {"]
    rust = [f'#[path = "{SYS}"] mod sys;', "use sys::*;", "use std::mem::*;", "fn main() {"]
    records = re.findall(r"pub struct (wp_\w+_t) \{(.*?)\n\}", SYS.read_text(), re.S)
    mirrored = {name: re.findall(r"^    pub (\w+):", body, re.M) for name, body in records}
    for name, fields in {**mirrored, **{k: v.split() for k, v in C_ONLY.items()}}.items():
        c.append(f'printf("{name} %zu %zu", sizeof({name}), _Alignof({name}));')
        if name in mirrored:
            rust.append(f'print!("{name} {{}} {{}}", size_of::<{name}>(), align_of::<{name}>());')
        for field in fields:
            c.append(f'printf(" {field}=%zu", offsetof({name}, {field}));')
            if name in mirrored:
                rust.append(f'print!(" {field}={{}}", offset_of!({name}, {field}));')
        c.append('puts("");')
        if name in mirrored:
            rust.append("println!();")
    c.append("}")
    rust.append("}")
    (directory / "probe.c").write_text("\n".join(c))
    (directory / "probe.rs").write_text("\n".join(rust))
    subprocess.run(
        ["cc", "-std=c11", "-I", ROOT / "include", "probe.c", "-o", "c"], cwd=directory, check=True
    )
    subprocess.run(
        ["rustc", "--edition=2021", "-Adead_code", "probe.rs", "-o", "rust"],
        cwd=directory,
        check=True,
    )
    layout = output(directory / "c")
    common = "".join(layout.splitlines(True)[: len(mirrored)])
    compare("Rust vs C", common, output(directory / "rust"))
    return layout


def main(library):
    if "Library soname: [libwebaiprovider.so.3]" not in output("readelf", "-d", library):
        raise SystemExit("Unexpected core SONAME")
    symbols = output("nm", "-D", "--defined-only", library)
    exports = sorted(re.findall(r"^\S+ \w (wp_\w+)$", symbols, re.M))
    with tempfile.TemporaryDirectory(dir=library.parent) as tmp:
        layout = layouts(Path(tmp))
    snapshot = Path(__file__).with_name("abi-linux-x86_64.txt")
    compare("ABI", snapshot.read_text(), layout + "\n".join(exports) + "\n")
    print(f"{len(layout.splitlines())} layouts, {len(exports)} exports")


if __name__ == "__main__":
    main(Path(sys.argv[1]).absolute())
