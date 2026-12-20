use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;

fn static_lib_name(target_os: &str) -> &'static str {
    if target_os == "windows" {
        "webaiprovider.lib"
    } else {
        "libwebaiprovider.a"
    }
}

fn find_prebuilt_lib_dir(
    manifest_dir: &Path,
    lib_name: &str,
) -> Option<(PathBuf, Option<PathBuf>)> {
    if let Ok(explicit) = env::var("WP_CORE_LIB_DIR") {
        let p = PathBuf::from(explicit);
        if p.join(lib_name).exists() {
            let repo_inc = manifest_dir.join("../../../include");
            let inc = repo_inc.exists().then_some(repo_inc);
            return Some((p, inc));
        }
    }
    let repo_root = manifest_dir.join("../../..");
    for candidate in [
        repo_root.join("build/release"),
        repo_root.join("build/release/Release"),
        repo_root.join("build/debug-asan"),
        repo_root.join("build"),
    ] {
        if candidate.join(lib_name).exists() {
            return Some((candidate, Some(repo_root.join("include"))));
        }
    }
    None
}

fn build_from_vendor_cmake(
    manifest_dir: &Path,
    target_os: &str,
    lib_name: &str,
) -> (PathBuf, PathBuf) {
    let vendor_dir = manifest_dir.join("vendor");
    if !vendor_dir.join("CMakeLists.txt").is_file() {
        panic!(
            "Could not locate {lib_name} and no vendored CMakeLists.txt found. Run `cmake --preset release && cmake --build --preset release`, set WP_CORE_LIB_DIR, or stage the crate with tools/package_rust_crates.py."
        );
    }

    let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR missing"));
    let build_dir = out_dir.join("wp_core_build");

    let mut cfg = Command::new("cmake");
    cfg.arg("-S")
        .arg(&vendor_dir)
        .arg("-B")
        .arg(&build_dir)
        .arg("-DCMAKE_BUILD_TYPE=Release")
        .arg("-DWP_BUILD_TESTS=OFF")
        .arg("-DWP_BUILD_BENCHMARKS=OFF")
        .arg("-DWP_BUILD_SHARED=OFF")
        .arg("-DWP_BUILD_ADDONS=OFF")
        .arg("-DCMAKE_POSITION_INDEPENDENT_CODE=ON");

    let vendored_yyjson = vendor_dir.join("third_party/yyjson");
    let bundled = vendored_yyjson.join("yyjson.h").is_file();
    if !bundled || env::var("WP_ALLOW_FETCH_DEPS").as_deref() == Ok("1") {
        cfg.arg("-DWP_ALLOW_FETCH_DEPS=ON");
    }
    if bundled {
        cfg.arg(format!("-DCMAKE_PREFIX_PATH={}", vendored_yyjson.display()));
    }

    let status = cfg.status().expect("failed to invoke cmake");
    assert!(status.success(), "cmake configure failed for webaiprovider");

    let build_status = Command::new("cmake")
        .arg("--build")
        .arg(&build_dir)
        .arg("--config")
        .arg("Release")
        .arg("--target")
        .arg("webaiprovider_static")
        .arg("--parallel")
        .status()
        .expect("failed to invoke cmake --build");
    assert!(
        build_status.success(),
        "cmake build failed for webaiprovider_static"
    );

    let lib_dir = if target_os == "windows" && build_dir.join("Release").join(lib_name).exists() {
        build_dir.join("Release")
    } else {
        build_dir
    };
    (lib_dir, vendor_dir.join("include"))
}

fn link_yyjson_if_bundled(lib_dir: &Path) {
    let candidates = [
        lib_dir.join("_deps/yyjson-build/libyyjson.a"),
        lib_dir.join("_deps/yyjson-build/Release/yyjson.lib"),
        lib_dir.join("_deps/yyjson-build/yyjson.lib"),
        lib_dir
            .parent()
            .unwrap_or(lib_dir)
            .join("_deps/yyjson-build/Release/yyjson.lib"),
    ];
    if let Some(bundled) = candidates.into_iter().find(|p| p.is_file()) {
        if let Some(dir) = bundled.parent() {
            println!("cargo:rustc-link-search=native={}", dir.display());
            println!("cargo:rustc-link-lib=static=yyjson");
            return;
        }
    }
    println!("cargo:rustc-link-lib=dylib=yyjson");
}

fn main() {
    println!("cargo:rerun-if-env-changed=WP_CORE_LIB_DIR");
    println!("cargo:rerun-if-env-changed=WP_ALLOW_FETCH_DEPS");
    println!("cargo:rerun-if-env-changed=DOCS_RS");

    if env::var_os("DOCS_RS").is_some() {
        return;
    }

    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    let lib_name = static_lib_name(&target_os);

    let (lib_dir, include_dir) = match find_prebuilt_lib_dir(&manifest_dir, lib_name) {
        Some((dir, inc)) => (
            dir,
            inc.unwrap_or_else(|| manifest_dir.join("vendor/include")),
        ),
        None => build_from_vendor_cmake(&manifest_dir, &target_os, lib_name),
    };

    let lib_dir = lib_dir.canonicalize().unwrap_or(lib_dir);
    if include_dir.exists() {
        let inc = include_dir.canonicalize().unwrap_or(include_dir);
        println!("cargo:rerun-if-changed={}", inc.display());
        println!("cargo:include={}", inc.display());
    }
    println!("cargo:lib_dir={}", lib_dir.display());
    println!(
        "cargo:rerun-if-changed={}",
        lib_dir.join(lib_name).display()
    );

    println!("cargo:rerun-if-env-changed=WP_CORE_LIB_DIR");
    println!("cargo:rerun-if-env-changed=WP_EXTRA_LIB_DIRS");

    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    let mut extra_lib_dirs: Vec<PathBuf> = Vec::new();
    if let Ok(extra) = env::var("WP_EXTRA_LIB_DIRS") {
        let sep = if target_os == "windows" { ';' } else { ':' };
        for raw in extra.split(sep).filter(|s| !s.trim().is_empty()) {
            let p = PathBuf::from(raw.trim());
            if p.exists() {
                let canon = p.canonicalize().unwrap_or(p);
                println!("cargo:rustc-link-search=native={}", canon.display());
                extra_lib_dirs.push(canon);
            }
        }
    }
    println!("cargo:rustc-link-lib=static=webaiprovider");
    link_yyjson_if_bundled(&lib_dir);

    if target_os == "windows" {
        println!("cargo:rustc-link-lib=dylib=libcurl");
        println!("cargo:rustc-link-lib=dylib=lz4");
        println!("cargo:rustc-link-lib=dylib=libcrypto");
        for search_dir in extra_lib_dirs.iter().chain(std::iter::once(&lib_dir)) {
            if let Some(zlib) = ["libzs", "zlib", "zs", "zlibstatic"]
                .iter()
                .find(|name| search_dir.join(format!("{name}.lib")).is_file())
            {
                println!("cargo:rustc-link-lib=static={zlib}");
                break;
            }
        }
        println!("cargo:rustc-link-lib=dylib=ws2_32");
        println!("cargo:rustc-link-lib=dylib=crypt32");
        println!("cargo:rustc-link-lib=dylib=secur32");
        println!("cargo:rustc-link-lib=dylib=iphlpapi");
        println!("cargo:rustc-link-lib=dylib=user32");
    } else {
        println!("cargo:rustc-link-lib=dylib=curl");
        println!("cargo:rustc-link-lib=dylib=lz4");
        println!("cargo:rustc-link-lib=dylib=crypto");
        match target_os.as_str() {
            "macos" | "ios" => println!("cargo:rustc-link-lib=dylib=c++"),
            "linux" | "android" => println!("cargo:rustc-link-lib=dylib=stdc++"),
            _ => {}
        }
    }
}
