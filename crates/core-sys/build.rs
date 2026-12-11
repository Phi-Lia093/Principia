fn main() {
    let manifest = std::path::PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let root = manifest.join("../..");
    let cdir = root.join("c");
    let src = cdir.join("src");
    println!("cargo:rerun-if-changed={}", cdir.display());

    let files = ["unity.c"];
    let mut build = cc::Build::new();
    build
        .std("c11")
        .include(cdir.join("include"))
        .include(src.clone())
        .warnings(true)
        .flag_if_supported("-fvisibility=hidden")
        .flag_if_supported("-Wno-unused-parameter");
    for f in files {
        build.file(src.join(f));
    }
    build.compile("principia_core");
}
