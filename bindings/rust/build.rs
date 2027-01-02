use std::env;
use std::path::PathBuf;

fn main() {
    println!("cargo:rerun-if-env-changed=CRUX_LIB_DIR");

    let lib_dir = match env::var_os("CRUX_LIB_DIR") {
        Some(raw) if !raw.is_empty() => {
            let dir = PathBuf::from(raw);
            let s = dir.to_string_lossy();
            assert!(
                !s.contains('\n') && !s.contains('\r'),
                "CRUX_LIB_DIR must not contain newline characters"
            );
            assert!(
                dir.is_dir(),
                "CRUX_LIB_DIR does not point to an existing directory: {}",
                dir.display()
            );
            Some(dir)
        }
        _ => {
            let manifest_dir = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").unwrap_or_default());
            manifest_dir
                .parent()
                .and_then(|p| p.parent())
                .and_then(|repo_root| {
                    ["build/Release", "build"]
                        .into_iter()
                        .map(|rel| repo_root.join(rel))
                        .find(|cand| cand.is_dir())
                })
        }
    };

    if let Some(dir) = lib_dir {
        let dir_str = dir.to_string_lossy();
        println!("cargo:rustc-link-search=native={dir_str}");
        if env::var_os("CARGO_CFG_UNIX").is_some() && !dir_str.contains(',') {
            println!("cargo:rustc-link-arg=-Wl,-rpath,{dir_str}");
        }
    }

    println!("cargo:rustc-link-lib=dylib=crux");
}
