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
        if candidate.join("libwebaiprovider.a").exists()
            || candidate.join("webaiprovider.lib").exists()
        {
            return candidate;
        }
    }
    panic!(
        "Could not locate libwebaiprovider. Run `cmake --preset release && cmake --build --preset release` or set WP_CORE_LIB_DIR."
    );
}

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let lib_dir = find_lib_dir(&manifest_dir).canonicalize().unwrap();

    println!("cargo:rerun-if-env-changed=WP_CORE_LIB_DIR");
    println!(
        "cargo:rerun-if-changed={}",
        manifest_dir.join("../../../include").display()
    );
    let name = if env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
        "webaiprovider.lib"
    } else {
        "libwebaiprovider.a"
    };
    println!("cargo:rerun-if-changed={}", lib_dir.join(name).display());
    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    println!("cargo:rustc-link-lib=static=webaiprovider");
    println!("cargo:rustc-link-lib=dylib=curl");
    println!("cargo:rustc-link-lib=dylib=lz4");
    println!("cargo:rustc-link-lib=dylib=yyjson");
    println!("cargo:rustc-link-lib=dylib=crypto");

    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    match target_os.as_str() {
        "macos" | "ios" => println!("cargo:rustc-link-lib=dylib=c++"),
        "linux" | "android" => println!("cargo:rustc-link-lib=dylib=stdc++"),
        _ => {}
    }
}
