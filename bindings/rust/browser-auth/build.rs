use std::env;
use std::path::{Path, PathBuf};

fn find_lib_dir(manifest_dir: &Path) -> PathBuf {
    if let Ok(explicit) = env::var("WP_CORE_LIB_DIR") {
        let p = PathBuf::from(explicit);
        if p.exists() {
            return p;
        }
    }
    let repo_root = manifest_dir.join("../../..");
    for candidate in [
        repo_root.join("build/release"),
        repo_root.join("build/debug-asan"),
        repo_root.join("build"),
    ] {
        if candidate.join("libwebaiprovider_browser_auth.a").exists()
            || candidate.join("webaiprovider_browser_auth.lib").exists()
        {
            return candidate;
        }
    }
    panic!(
        "Could not locate libwebaiprovider_browser_auth. Run `cmake --preset release && cmake --build --preset release` or set WP_CORE_LIB_DIR."
    );
}

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let lib_dir = find_lib_dir(&manifest_dir).canonicalize().unwrap();

    println!("cargo:rerun-if-env-changed=WP_CORE_LIB_DIR");
    println!(
        "cargo:rerun-if-changed={}",
        manifest_dir
            .join("../../../include/webaiprovider/browser_auth.h")
            .display()
    );
    let name = if env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
        "webaiprovider_browser_auth.lib"
    } else {
        "libwebaiprovider_browser_auth.a"
    };
    println!("cargo:rerun-if-changed={}", lib_dir.join(name).display());
    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    println!("cargo:rustc-link-lib=static=webaiprovider_browser_auth");
    println!("cargo:rustc-link-lib=static=webaiprovider");
    println!("cargo:rustc-link-lib=dylib=sqlite3");

    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    if target_os == "linux" {
        println!("cargo:rustc-link-lib=dylib=dl");
    } else if target_os == "macos" {
        println!("cargo:rustc-link-lib=framework=Security");
    } else if target_os == "windows" {
        println!("cargo:rustc-link-lib=dylib=crypt32");
    }
}
