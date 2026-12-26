use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;

fn addon_lib_name(target_os: &str) -> &'static str {
    if target_os == "windows" {
        "webaiprovider_browser_auth.lib"
    } else {
        "libwebaiprovider_browser_auth.a"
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
            return Some((p, repo_inc.exists().then_some(repo_inc)));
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

fn build_from_vendor_cmake(manifest_dir: &Path, target_os: &str, lib_name: &str) -> PathBuf {
    let vendor_dir = manifest_dir.join("vendor");
    if !vendor_dir.join("CMakeLists.txt").is_file() {
        panic!(
            "Could not locate {lib_name} and no vendored CMakeLists.txt found. Run `cmake --preset release && cmake --build --preset release`, set WP_CORE_LIB_DIR, or stage the crate with tools/package_rust_crates.py."
        );
    }

    let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR missing"));
    let build_dir = out_dir.join("wp_browser_auth_build");

    let mut cfg = Command::new("cmake");
    cfg.arg("-S")
        .arg(&vendor_dir)
        .arg("-B")
        .arg(&build_dir)
        .arg("-DCMAKE_BUILD_TYPE=Release")
        .arg("-DWP_BUILD_TESTS=OFF")
        .arg("-DWP_BUILD_BENCHMARKS=OFF")
        .arg("-DWP_BUILD_SHARED=OFF")
        .arg("-DWP_BUILD_ADDONS=ON")
        .arg("-DCMAKE_POSITION_INDEPENDENT_CODE=ON");

    if env::var("WP_ALLOW_FETCH_DEPS").as_deref() == Ok("1")
        || !vendor_dir.join("third_party/yyjson/yyjson.h").is_file()
    {
        cfg.arg("-DWP_ALLOW_FETCH_DEPS=ON");
    }

    let status = cfg.status().expect("failed to invoke cmake");
    assert!(
        status.success(),
        "cmake configure failed for webai-provider-browser-auth"
    );

    let build_status = Command::new("cmake")
        .arg("--build")
        .arg(&build_dir)
        .arg("--config")
        .arg("Release")
        .arg("--target")
        .arg("webaiprovider_browser_auth_static")
        .arg("--parallel")
        .status()
        .expect("failed to invoke cmake --build");
    assert!(
        build_status.success(),
        "cmake build failed for webaiprovider_browser_auth_static"
    );

    if target_os == "windows" && build_dir.join("Release").join(lib_name).exists() {
        build_dir.join("Release")
    } else {
        build_dir
    }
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
    let lib_name = addon_lib_name(&target_os);

    let (lib_dir, include_dir) = match find_prebuilt_lib_dir(&manifest_dir, lib_name) {
        Some((dir, inc)) => (dir, inc),
        None => (
            build_from_vendor_cmake(&manifest_dir, &target_os, lib_name),
            None,
        ),
    };

    let lib_dir = lib_dir.canonicalize().unwrap_or(lib_dir);
    if let Some(inc) =
        include_dir.or_else(|| env::var_os("DEP_WEBAIPROVIDER_INCLUDE").map(PathBuf::from))
    {
        if inc.join("webaiprovider/browser_auth.h").exists() {
            println!(
                "cargo:rerun-if-changed={}",
                inc.join("webaiprovider/browser_auth.h").display()
            );
        }
    }

    println!(
        "cargo:rerun-if-changed={}",
        lib_dir.join(lib_name).display()
    );
    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    println!("cargo:rustc-link-lib=static=webaiprovider_browser_auth");
    if let Some(core_dir) = env::var_os("DEP_WEBAIPROVIDER_LIB_DIR").map(PathBuf::from) {
        println!("cargo:rustc-link-search=native={}", core_dir.display());
    }
    println!("cargo:rustc-link-lib=static=webaiprovider");
    println!("cargo:rustc-link-lib=dylib=sqlite3");

    if target_os == "linux" {
        println!("cargo:rustc-link-lib=dylib=dl");
    } else if target_os == "macos" {
        println!("cargo:rustc-link-lib=framework=Security");
    } else if target_os == "windows" {
        println!("cargo:rustc-link-lib=dylib=crypt32");
        println!("cargo:rustc-link-lib=dylib=advapi32");
    }
}
