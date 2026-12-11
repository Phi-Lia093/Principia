//! Embedded shader source sanity checks (no GL context needed).
//!
//! These guard the M4 feature contract: GLSL 3.30, logarithmic depth in the
//! vertex stages, `gl_FragDepth` for raycast surfaces, the four impostor
//! modes, and no texture-sampler dependency (M4 renders flat/procedural).

use principia_render::shaders::{COLOR_FS, COLOR_VS, SPHERE_FS, SPHERE_VS};

fn assert_gl_330(source: &str, name: &str) {
    assert!(
        source.starts_with("#version 330 core"),
        "{name} must declare GLSL 330 core"
    );
}

#[test]
fn all_shaders_are_glsl_330_core() {
    assert_gl_330(SPHERE_VS, "SPHERE_VS");
    assert_gl_330(SPHERE_FS, "SPHERE_FS");
    assert_gl_330(COLOR_VS, "COLOR_VS");
    assert_gl_330(COLOR_FS, "COLOR_FS");
}

#[test]
fn vertex_stages_apply_logarithmic_depth_from_clip_w() {
    for (name, source) in [("SPHERE_VS", SPHERE_VS), ("COLOR_VS", COLOR_VS)] {
        assert!(source.contains("u_fcoef"), "{name} needs the fcoef uniform");
        assert!(
            source.contains("log2"),
            "{name} needs the log-depth mapping"
        );
        assert!(
            source.contains("p.w"),
            "{name} must use clip w (camera-space forward z)"
        );
        assert!(
            source.contains("u_proj"),
            "{name} needs the projection uniform"
        );
    }
}

#[test]
fn impostor_fragment_stage_writes_logarithmic_frag_depth_for_raycasts() {
    assert!(SPHERE_FS.contains("gl_FragDepth"));
    assert!(SPHERE_FS.contains("depth_from_z"));
    assert!(SPHERE_FS.contains("u_fcoef"));
    // All four impostor modes are present: surface (default), star glow,
    // atmosphere shell and planetary ring.
    assert!(SPHERE_FS.contains("u_glow == 3"));
    assert!(SPHERE_FS.contains("u_glow == 2"));
    assert!(SPHERE_FS.contains("u_glow == 1"));
    assert!(SPHERE_FS.contains("u_emissive"));
    assert!(SPHERE_FS.contains("u_radius2"));
    assert!(SPHERE_FS.contains("u_pole"));
    assert!(SPHERE_FS.contains("u_rin"));
    assert!(SPHERE_FS.contains("u_rout"));
}

#[test]
fn ring_bands_are_procedural_not_textured() {
    assert!(SPHERE_FS.contains("ring_band_alpha"));
    assert!(SPHERE_FS.contains("smoothstep"));
    assert!(SPHERE_FS.contains("Cassini") || SPHERE_FS.contains("sin("));
    // M4 has no surface/ring textures yet (documented simplification).
    assert!(!SPHERE_FS.contains("sampler2D"));
    assert!(!SPHERE_FS.contains("texture("));
}

#[test]
fn atmosphere_is_a_raycast_shell_occluded_by_the_planet() {
    // The shell pass rejects rays that miss the shell and rays that land on
    // the solid planet disk.
    assert!(SPHERE_FS.contains("rs * rs - h2 < 0.0"));
    assert!(SPHERE_FS.contains("rp * rp - h2 >= 0.0"));
    // Stable ray/sphere intersection (perpendicular distance form).
    assert!(SPHERE_FS.contains("cross(dir, oc)"));
}

#[test]
fn colour_fragment_stage_is_plain_rgba() {
    assert!(COLOR_FS.contains("frag = v_rgba"));
}
