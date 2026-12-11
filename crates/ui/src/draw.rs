//! Immediate-mode egui screens (M3).  All strings come from Fluent.

use egui::{Align, Button, Context, Layout, RichText, ScrollArea, Ui};

use principia_data::I18n;

use crate::model::{Command, RebindSlot, Screen, UiModel};

pub fn draw(ctx: &Context, model: &mut UiModel, i18n: &I18n) -> Vec<Command> {
    let mut cmds = Vec::new();
    egui::TopBottomPanel::bottom("status_bar").show(ctx, |ui| {
        draw_status(ui, model, i18n);
    });
    egui::CentralPanel::default().show(ctx, |ui| match model.screen {
        Screen::Title => draw_title(ui, model, i18n, &mut cmds),
        Screen::NewWorld => draw_new_world(ui, model, i18n, &mut cmds),
        Screen::LoadWorld => draw_load_world(ui, model, i18n, &mut cmds),
        Screen::Saves => draw_saves(ui, model, i18n, &mut cmds),
        Screen::Settings => draw_settings(ui, model, i18n, &mut cmds),
        Screen::InGame => draw_in_game(ui, model, i18n, &mut cmds),
    });
    cmds
}

fn draw_status(ui: &mut Ui, model: &UiModel, i18n: &I18n) {
    ui.horizontal(|ui| {
        match &model.status {
            Some(s) => {
                let detail = if s.detail.is_empty() {
                    String::new()
                } else {
                    format!(": {}", s.detail)
                };
                ui.label(format!("{}{}", i18n.text(&s.key), detail));
            }
            None => {
                ui.label(i18n.text("m3_ready"));
            }
        }
        if ui.available_width() > 200.0 {
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                ui.label(format!(
                    "{}: {}",
                    i18n.text("m3_language"),
                    model.settings.language
                ));
            });
        }
    });
}

fn draw_title(ui: &mut Ui, model: &mut UiModel, i18n: &I18n, cmds: &mut Vec<Command>) {
    ui.vertical_centered(|ui| {
        ui.add_space(80.0);
        ui.heading(RichText::new(i18n.text("title_main")).size(38.0));
        ui.add_space(8.0);
        ui.label(i18n.text("m3_subtitle"));
        ui.add_space(48.0);
        if ui
            .add_sized([240.0, 34.0], Button::new(i18n.text("m3_new_world")))
            .clicked()
        {
            model.open_new_world();
        }
        if ui
            .add_sized([240.0, 34.0], Button::new(i18n.text("m3_load_world")))
            .clicked()
        {
            model.open_load_world();
        }
        if ui
            .add_sized([240.0, 34.0], Button::new(i18n.text("m3_settings")))
            .clicked()
        {
            model.open_settings();
        }
        if ui
            .add_sized([240.0, 34.0], Button::new(i18n.text("m3_quit")))
            .clicked()
        {
            cmds.push(Command::Quit);
        }
    });
}

fn draw_new_world(ui: &mut Ui, model: &mut UiModel, i18n: &I18n, cmds: &mut Vec<Command>) {
    ui.heading(i18n.text("m3_new_world"));
    ui.add_space(12.0);
    match &model.scenario {
        Some(sc) => {
            ui.label(format!("{}: {}", i18n.text("m3_scenario"), sc.name));
            ui.label(format!("{}: {}", i18n.text("m3_bodies"), sc.bodies));
            ui.label(format!("{}: {}", i18n.text("m3_kernels"), sc.kernels));
        }
        None => {
            ui.label(i18n.text("m3_load_failed"));
        }
    }
    ui.add_space(20.0);
    if ui.button(i18n.text("m3_start")).clicked() {
        cmds.push(Command::StartNewWorld);
    }
    if ui.button(i18n.text("m3_back")).clicked() {
        cmds.push(Command::Back);
    }
}

fn draw_load_world(ui: &mut Ui, model: &mut UiModel, i18n: &I18n, cmds: &mut Vec<Command>) {
    ui.heading(i18n.text("m3_load_world"));
    ui.add_space(6.0);
    if model.worlds.is_empty() {
        ui.label(i18n.text("m3_no_worlds"));
    } else {
        ui.label(i18n.text("m3_double_click_hint"));
        ScrollArea::vertical().max_height(360.0).show(ui, |ui| {
            for i in 0..model.worlds.len() {
                let name = model.worlds[i].name.clone();
                let saves = model.worlds[i].savepoints.len();
                let selected = model.selected_world == Some(i);
                let text = format!("{name}  ({saves})");
                let resp = ui.selectable_label(selected, text);
                if resp.clicked() {
                    model.select_world(i);
                }
                if resp.double_clicked() {
                    model.select_world(i);
                    model.open_saves();
                }
            }
        });
    }
    ui.add_space(10.0);
    ui.horizontal(|ui| {
        let can_open = model.selected_world.is_some();
        if ui
            .add_enabled(can_open, Button::new(i18n.text("m3_open")))
            .clicked()
        {
            model.open_saves();
        }
        if ui.button(i18n.text("m3_back")).clicked() {
            cmds.push(Command::Back);
        }
    });
}

fn draw_saves(ui: &mut Ui, model: &mut UiModel, i18n: &I18n, cmds: &mut Vec<Command>) {
    let Some(world) = model.selected_world_entry().cloned() else {
        ui.label(i18n.text("m3_no_selection"));
        if ui.button(i18n.text("m3_back")).clicked() {
            cmds.push(Command::Back);
        }
        return;
    };
    ui.heading(format!("{} {}", i18n.text("m3_saves_for"), world.name));
    ui.add_space(6.0);
    if world.savepoints.is_empty() {
        ui.label(i18n.text("m3_no_selection"));
    } else {
        ScrollArea::vertical().max_height(260.0).show(ui, |ui| {
            for (i, slot) in world.savepoints.iter().enumerate() {
                let selected = model.selected_savepoint == Some(i);
                if ui
                    .selectable_label(selected, format!("{} {}", i18n.text("m3_slot"), slot))
                    .clicked()
                {
                    model.select_savepoint(i);
                }
            }
        });
    }
    ui.add_space(8.0);
    ui.horizontal(|ui| {
        let can_load = model.selected_savepoint_name().is_some();
        if ui
            .add_enabled(can_load, Button::new(i18n.text("m3_load")))
            .clicked()
        {
            if let Some(slot) = model.selected_savepoint_name().map(str::to_string) {
                cmds.push(Command::LoadSavepoint {
                    world: world.path.clone(),
                    slot,
                });
            }
        }
        if ui.button(i18n.text("m3_back")).clicked() {
            cmds.push(Command::Back);
        }
    });
    ui.separator();
    ui.horizontal(|ui| {
        ui.label(i18n.text("m3_name"));
        ui.text_edit_singleline(&mut model.rename_draft);
        if ui.button(i18n.text("m3_apply")).clicked() {
            let name = model.rename_draft.trim().to_string();
            if !name.is_empty() {
                cmds.push(Command::RenameWorld {
                    path: world.path.clone(),
                    name,
                });
            }
        }
        if ui.button(i18n.text("m3_delete")).clicked() {
            cmds.push(Command::DeleteWorld(world.path.clone()));
        }
    });
}

fn draw_settings(ui: &mut Ui, model: &mut UiModel, i18n: &I18n, cmds: &mut Vec<Command>) {
    ui.heading(i18n.text("m3_settings"));
    ui.add_space(8.0);
    ui.horizontal(|ui| {
        ui.label(i18n.text("m3_language"));
        let languages = model.languages.clone();
        let current = model.settings.language.clone();
        egui::ComboBox::from_id_salt("language")
            .selected_text(current.clone())
            .show_ui(ui, |ui| {
                for lang in &languages {
                    if ui.selectable_label(lang == &current, lang).clicked() && lang != &current {
                        model.set_language(lang.clone());
                        cmds.push(Command::SetLanguage(lang.clone()));
                    }
                }
            });
    });
    ui.add_space(8.0);
    ui.label(i18n.text("m3_hotkeys"));
    ScrollArea::vertical().max_height(260.0).show(ui, |ui| {
        let bindings: Vec<(String, String, Option<String>)> = model
            .settings
            .hotkeys
            .iter()
            .map(|(k, b)| (k.clone(), b.primary.clone(), b.secondary.clone()))
            .collect();
        egui::Grid::new("hotkey_grid")
            .num_columns(3)
            .spacing([12.0, 4.0])
            .show(ui, |ui| {
                ui.label(i18n.text("m3_action"));
                ui.label(i18n.text("m3_primary"));
                ui.label(i18n.text("m3_secondary"));
                ui.end_row();
                for (action, primary, secondary) in bindings {
                    ui.label(&action);
                    let primary_label =
                        rebind_label(model, &action, RebindSlot::Primary, &primary, i18n);
                    if ui.button(primary_label).clicked() {
                        model.begin_rebind(&action, RebindSlot::Primary);
                    }
                    let secondary_label = match &secondary {
                        Some(k) => rebind_label(model, &action, RebindSlot::Secondary, k, i18n),
                        None => i18n.text("m3_rebind"),
                    };
                    if ui.button(secondary_label).clicked() {
                        model.begin_rebind(&action, RebindSlot::Secondary);
                    }
                    ui.end_row();
                }
            });
    });
    ui.add_space(8.0);
    ui.horizontal(|ui| {
        if ui.button(i18n.text("m3_save")).clicked() {
            cmds.push(Command::SaveSettings(model.settings.clone()));
        }
        if ui.button(i18n.text("m3_back")).clicked() {
            cmds.push(Command::Back);
        }
    });
}

fn rebind_label(
    model: &UiModel,
    action: &str,
    slot: RebindSlot,
    current: &str,
    i18n: &I18n,
) -> String {
    let waiting = model
        .rebinding
        .as_ref()
        .is_some_and(|t| t.action == action && t.slot == slot);
    if waiting {
        i18n.text("m3_press_key")
    } else {
        current.to_string()
    }
}

fn draw_in_game(ui: &mut Ui, model: &mut UiModel, i18n: &I18n, cmds: &mut Vec<Command>) {
    ui.heading(i18n.text("m3_in_game"));
    ui.add_space(8.0);
    if let Some(info) = model.in_game_info() {
        ui.label(format!("{}: {}", i18n.text("m3_world_name"), info.name));
        ui.label(format!("{}: {}", i18n.text("m3_bodies"), info.bodies));
        ui.label(format!(
            "{}: {}",
            i18n.text("m3_time"),
            format_sim_time(info.sim_time)
        ));
    } else {
        ui.label(i18n.text("m3_loading"));
    }
    ui.add_space(16.0);
    if ui.button(i18n.text("m3_back")).clicked() {
        cmds.push(Command::Back);
    }
}

fn format_sim_time(t: f64) -> String {
    if !t.is_finite() {
        return "?".to_string();
    }
    if t.abs() < 3600.0 {
        format!("{t:.1} s")
    } else if t.abs() < 86400.0 {
        format!("{:.3} h", t / 3600.0)
    } else {
        format!("{:.3} d", t / 86400.0)
    }
}
