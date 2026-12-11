//! M4/M5 in-game HUD (egui overlay over the 3D canvas).

use egui::{Grid, ScrollArea, Ui};

use principia_data::I18n;

use crate::model::{Command, UiModel};

pub fn draw_in_game(ui: &mut Ui, model: &mut UiModel, i18n: &I18n, cmds: &mut Vec<Command>) {
    let h = model.game.clone();
    ui.horizontal(|ui| {
        ui.heading(format!("T+{}", format_clock(h.time)));
        ui.separator();
        ui.label(if h.paused {
            i18n.text("m4_paused")
        } else {
            format!("{} {:.0}x", i18n.text("m4_warp"), h.warp_rate)
        });
        if ui.small_button(i18n.text("m4_warp_down")).clicked() {
            cmds.push(Command::WarpDown);
        }
        if ui.small_button(i18n.text("m4_warp_up")).clicked() {
            cmds.push(Command::WarpUp);
        }
        let pause_label = if h.paused {
            i18n.text("m4_resume")
        } else {
            i18n.text("m4_pause")
        };
        if ui.small_button(pause_label).clicked() {
            cmds.push(Command::TogglePause);
        }
        ui.separator();
        ui.label(i18n.text("m4_frame"));
        if !h.frames.is_empty() {
            egui::ComboBox::from_id_salt("frame_combo")
                .selected_text(h.frame.clone())
                .show_ui(ui, |ui| {
                    for f in &h.frames {
                        if ui.selectable_label(f == &h.frame, f).clicked() && f != &h.frame {
                            cmds.push(Command::SetFrame(f.clone()));
                        }
                    }
                });
        }
        if h.dead {
            ui.separator();
            ui.colored_label(egui::Color32::RED, i18n.text("m4_dead"));
        }
    });
    ui.separator();
    ui.columns(2, |cols| {
        let ui = &mut cols[0];
        Grid::new("telemetry")
            .num_columns(2)
            .spacing([16.0, 4.0])
            .show(ui, |ui| {
                ui.label(i18n.text("m4_central"));
                ui.label(&h.central_name);
                ui.end_row();
                ui.label(i18n.text("m4_speed"));
                ui.label(format!("{:.1} {}", h.speed, i18n.text("m4_mps")));
                ui.end_row();
                ui.label(i18n.text("m4_altitude"));
                ui.label(format!("{:.1} {}", h.altitude / 1000.0, i18n.text("m4_km")));
                ui.end_row();
                ui.label(i18n.text("m4_skin_temp"));
                ui.label(format!("{:.1} K", h.skin_temp));
                ui.end_row();
                ui.label(i18n.text("m4_dv_used"));
                ui.label(format!("{:.1} {}", h.dv_used, i18n.text("m4_mps")));
                ui.end_row();
                ui.label(i18n.text("m4_apoapsis"));
                ui.label(format!(
                    "{:.1} {}",
                    h.ap_radius / 1000.0,
                    i18n.text("m4_km")
                ));
                ui.end_row();
                ui.label(i18n.text("m4_periapsis"));
                ui.label(format!(
                    "{:.1} {}",
                    h.pe_radius / 1000.0,
                    i18n.text("m4_km")
                ));
                ui.end_row();
                ui.label(i18n.text("m4_an"));
                ui.label(format!("{:.1}°", h.an_deg));
                ui.end_row();
                ui.label(i18n.text("m4_dn"));
                ui.label(format!("{:.1}°", h.dn_deg));
                ui.end_row();
                ui.label(i18n.text("m4_prediction"));
                ui.label(format!(
                    "{} {}",
                    if h.prediction_ready {
                        i18n.text("m4_pred_ready")
                    } else {
                        i18n.text("m4_pred_waiting")
                    },
                    if h.prediction_horizon > 0.0 {
                        format!("({})", format_clock(h.prediction_horizon))
                    } else {
                        String::new()
                    }
                ));
                ui.end_row();
                if let Some(impact) = &h.impact {
                    ui.label(i18n.text("m4_impact"));
                    ui.label(impact);
                    ui.end_row();
                }
            });
        ui.add_space(8.0);
        if h.engine_accel > 0.0 {
            ui.label(i18n.text("m4_throttle"));
            let mut throttle = h.throttle;
            if ui
                .add(egui::Slider::new(&mut throttle, 0.0..=1.0).fixed_decimals(2))
                .changed()
            {
                cmds.push(Command::SetThrottle(throttle));
            }
            ui.label(format!(
                "{}: {:.2} {}",
                i18n.text("m4_engine"),
                h.engine_accel,
                i18n.text("m4_mps")
            ));
            let mut rcs = h.rcs;
            if ui.checkbox(&mut rcs, i18n.text("m4_rcs")).clicked() {
                cmds.push(Command::ToggleRcs);
            }
            let mut follow = h.track_ship;
            if ui.checkbox(&mut follow, i18n.text("m4_follow")).clicked() {
                cmds.push(Command::ToggleTrackShip);
            }
        }

        let ui = &mut cols[1];
        ui.heading(i18n.text("m4_plan"));
        if h.nodes.is_empty() {
            ui.label(i18n.text("m4_no_nodes"));
        } else {
            ScrollArea::vertical()
                .id_salt("nodes")
                .max_height(140.0)
                .show(ui, |ui| {
                    for (i, node) in h.nodes.iter().enumerate() {
                        let label = format!(
                            "T+{}  Δv {:.1} {}{}",
                            format_clock(node.burn_time),
                            vector_mag(node.dv_tnb),
                            i18n.text("m4_mps"),
                            if node.executed { "  ✓" } else { "" }
                        );
                        if ui.selectable_label(h.selected == Some(i), label).clicked() {
                            cmds.push(Command::SelectNode(i));
                        }
                    }
                });
        }
        ui.horizontal(|ui| {
            if ui.button(i18n.text("m4_add_node")).clicked() {
                cmds.push(Command::AddNode);
            }
            if let Some(sel) = h.selected {
                if ui.button(i18n.text("m4_delete_node")).clicked() {
                    cmds.push(Command::RemoveNode(sel));
                }
                if ui.button(i18n.text("m4_warp_to_node")).clicked() {
                    cmds.push(Command::WarpToNext);
                }
            }
        });
        if let Some(sel) = h.selected {
            if let Some(node) = h.nodes.get(sel) {
                ui.separator();
                ui.label(format!(
                    "{}: T+{}",
                    i18n.text("m4_burn_time"),
                    format_clock(node.burn_time)
                ));
                let mut burn_time = node.burn_time;
                if ui
                    .add(
                        egui::DragValue::new(&mut burn_time)
                            .speed(60.0)
                            .range(0.0..=1.0e10),
                    )
                    .changed()
                {
                    cmds.push(Command::SetNodeTime {
                        index: sel,
                        burn_time,
                    });
                }
                ui.label(i18n.text("m4_dv_tnb"));
                let mut dv = node.dv_tnb;
                let mut changed = false;
                for (axis, name) in [(0usize, "m4_t"), (1, "m4_n"), (2, "m4_b")] {
                    ui.horizontal(|ui| {
                        ui.label(i18n.text(name));
                        if ui
                            .add(
                                egui::DragValue::new(&mut dv[axis])
                                    .speed(1.0)
                                    .range(-10000.0..=10000.0)
                                    .fixed_decimals(1),
                            )
                            .changed()
                        {
                            changed = true;
                        }
                    });
                }
                if changed {
                    cmds.push(Command::SetNodeDv {
                        index: sel,
                        dv_tnb: dv,
                    });
                }
            }
        }
    });
    ui.separator();
    ui.horizontal(|ui| {
        if ui.button(i18n.text("m4_back_title")).clicked() {
            cmds.push(Command::BackToTitle);
        }
        if !h.status.is_empty() {
            ui.separator();
            ui.label(&h.status);
        }
    });
}

fn vector_mag(v: [f64; 3]) -> f64 {
    (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt()
}

fn format_clock(t: f64) -> String {
    if !t.is_finite() {
        return "?".to_string();
    }
    let neg = t < 0.0;
    let t = t.abs();
    let days = (t / 86400.0).floor();
    let rem = t - days * 86400.0;
    let hh = (rem / 3600.0).floor();
    let mm = ((rem - hh * 3600.0) / 60.0).floor();
    let ss = (rem - hh * 3600.0 - mm * 60.0).floor();
    let sign = if neg { "-" } else { "" };
    if days > 0.0 {
        format!("{sign}{:.0}d {:.0}:{:.0}:{:.0}", days, hh, mm, ss)
    } else {
        format!("{sign}{:.0}:{:.0}:{:.0}", hh, mm, ss)
    }
}
