
#include "../global.h"

i32 _tab_sounds_draw_i;
i32 tab_sounds_drag_pos = -1;

void tab_sounds_delete_sound_on_next_frame(slot_sound_t *sound) {
	i32 i = array_index_of(g_project->_->sounds, sound);
	if (ui_view2d_sound_playing == sound->sound) {
		ui_view2d_stop_sound();
	}
	context_select_sound(i == g_project->_->sounds->length - 1 ? i - 1 : i + 1);
	data_delete_sound(g_project->_->sounds->buffer[i]->file);
	meta_free(g_project->_->sounds->buffer[i]->meta);
	g_project->_->sounds->buffer[i]->meta = NULL;
	array_splice(g_project->_->sounds, i, 1);
}

void tab_sounds_delete_sound(slot_sound_t *sound) {
	sys_notify_on_next_frame(&tab_sounds_delete_sound_on_next_frame, sound);
	ui_dock_redraw(2);
}

static void tab_sounds_delete_one(void *sound) {
	tab_sounds_delete_sound(sound);
}

static void tab_sounds_delete_selected() {
	asset_tray_delete_selected(META_CATEGORY_SOUND, &tab_sounds_delete_one, NULL, 0, false);
}

static any_array_t *_tab_sounds_export_sounds;

char *tab_sounds_ext(slot_sound_t *sound) {
	return path_has_ext(sound->file, "ogg") ? ".ogg" : ".wav";
}

buffer_t *tab_sounds_get_bytes(slot_sound_t *sound) {
	if (g_project->packed_assets != NULL) {
		for (i32 i = 0; i < g_project->packed_assets->length; ++i) {
			packed_asset_t *pa = g_project->packed_assets->buffer[i];
			if (string_equals(pa->name, sound->file)) {
				return pa->bytes;
			}
		}
	}
	return iron_load_blob(sound->file);
}

static void tab_sounds_save(slot_sound_t *sound, char *file) {
	buffer_t *bytes = tab_sounds_get_bytes(sound);
	if (bytes == NULL) {
		console_error(string("%s %s", tr("Failed to read sound:"), sound->file));
		return;
	}
	iron_file_save_bytes(file, bytes, bytes->length);
}

void tab_sounds_export(char *path) {
	if (_tab_sounds_export_sounds->length > 1) {
		for (i32 i = 0; i < _tab_sounds_export_sounds->length; ++i) {
			slot_sound_t *sound = _tab_sounds_export_sounds->buffer[i];
			if (array_index_of(g_project->_->sounds, sound) == -1) {
				continue;
			}
			char *ext  = tab_sounds_ext(sound);
			char *name = ends_with(sound->name, ext) ? substring(sound->name, 0, string_length(sound->name) - string_length(ext)) : sound->name;
			tab_sounds_save(sound, asset_selection_unique_path(path, name, ext + 1, NULL));
		}
		return;
	}
	slot_sound_t *sound = _tab_sounds_export_sounds->buffer[0];
	char         *ext   = tab_sounds_ext(sound);
	char         *f     = ui_files_filename;
	if (string_equals(f, "")) {
		f = string_copy(tr("untitled"));
	}
	if (!path_has_ext(f, ext + 1)) {
		f = string("%s%s", f, ext);
	}
	tab_sounds_save(sound, string("%s%s%s", path, PATH_SEP, f));
}

void tab_sounds_draw_context_menu_draw() {
	i32 i = _tab_sounds_draw_i;
	if (ui_menu_button(tr("Export"), "", ICON_EXPORT)) {
		slot_sound_t *sound       = g_project->_->sounds->buffer[i];
		_tab_sounds_export_sounds = asset_selection_get(META_CATEGORY_SOUND);
		ui_files_filename         = string_copy(sound->name);
		ui_files_show(substring(tab_sounds_ext(sound), 1, 4), true, false, &tab_sounds_export);
	}
	if (ui_menu_button(tr("Delete"), "delete", ICON_DELETE)) {
		tab_sounds_delete_selected();
	}
}

void tab_sounds_draw_context_menu(void *_) {
	context_select_sound(_tab_sounds_draw_i);
	ui_menu_draw(&tab_sounds_draw_context_menu_draw, -1, -1);
}

void tab_sounds_draw_select_sound(void *_) {
	i32 i = _tab_sounds_draw_i;
	context_select_sound(i);
}

char *tab_sounds_search = "";

void tab_sounds_draw(i32 *htab) {
	if (ui_tab(htab, tr("Sounds"), false, -1, false) && g_ui->_window_h > ui_statusbar_default_h * UI_SCALE()) {

		ui_begin_sticky();

		f32_array_t *row = string_equals(tab_sounds_search, "") ? f32_array_create_from_raw(
		                                                              (f32[]){
		                                                                  -100,
		                                                                  -100,
		                                                                  -200,
		                                                              },
		                                                              3)
		                                                        : f32_array_create_from_raw(
		                                                              (f32[]){
		                                                                  -100,
		                                                                  -100,
		                                                                  -200,
		                                                                  -40,
		                                                              },
		                                                              4);
		ui_row(row);

		if (ui_icon_button(tr("Import"), ICON_IMPORT, UI_ALIGN_CENTER)) {
			project_import_asset("wav,ogg", true);
		}

		if (ui_icon_button(tr("2D View"), ICON_WINDOW, UI_ALIGN_CENTER)) {
			ui_base_show_2d_view(VIEW_2D_TYPE_SOUND);
		}

		ui_text_input(&tab_sounds_search, tr("Search"), UI_ALIGN_LEFT, true, true);
		if (g_ui->is_ctrl_down && g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_F) {
			ui_start_text_edit(&tab_sounds_search, UI_ALIGN_LEFT);
		}
		if (!string_equals(tab_sounds_search, "") && (ui_button(tr("X"), UI_ALIGN_CENTER, "") || g_ui->is_escape_down)) {
			tab_sounds_search = "";
		}

		ui_end_sticky();
		ui_separator(3, false);

		char *search = to_lower_case(tab_sounds_search);

		f32 a     = ui_base_asset_scale();
		i32 slotw = math_floor((50 * a + 1) * UI_SCALE());
		i32 num   = math_floor(g_ui->_window_w / (float)slotw);
		if (num == 0) {
			return;
		}

		i32_array_t *filtered = asset_tray_filter(META_CATEGORY_SOUND, search);
		asset_tray_begin(META_CATEGORY_SOUND, search, filtered);

		bool drag_pos_set = false;
		f32  uix          = 0.0;
		f32  uiy          = 0.0;
		i32  imgw_val     = math_floor(50 * a * UI_SCALE());

		for (i32 row = 0; row < math_floor(math_ceil(filtered->length / (float)num)); ++row) {
			i32          mult = g_config->show_asset_names ? 2 : 1;
			f32_array_t *ar   = f32_array_create_from_raw((f32[]){}, 0);
			for (i32 i = 0; i < num * mult; ++i) {
				f32_array_push(ar, 1 / (float)num);
			}
			ui_row(ar);

			g_ui->_x += 2 * UI_SCALE();
			f32 off = g_config->show_asset_names ? UI_ELEMENT_OFFSET() * 10.0 + (a - 1) * 50 * UI_SCALE() : 6;
			if (row > 0) {
				g_ui->_y += off;
			}

			for (i32 j = 0; j < num; ++j) {
				i32 imgw = math_floor(50 * a * UI_SCALE());
				i32 fi   = j + row * num;
				if (fi >= filtered->length) {
					ui_end_element_of_size(imgw);
					if (g_config->show_asset_names) {
						ui_end_element_of_size(0);
					}
					continue;
				}
				i32 i = filtered->buffer[fi];

				gpu_texture_t *img = g_project->_->sounds->buffer[i]->image;

				slot_sound_t *sound = g_project->_->sounds->buffer[i];
				i32           w     = 50 * a;
				uix                 = g_ui->_x;
				uiy                 = g_ui->_y;
				asset_tray_plate_draw(META_CATEGORY_SOUND, sound, uix, uiy, -1, -1, w + 2, w + 2);
				asset_selection_marquee_cell(sound, uix, uiy, imgw_val, imgw_val);
				gpu_texture_t *tile_icons = resource_get("icons.k");
				i32            tile       = UI_SCALE() > 1 ? 100 : 50;
				if (tile == 50 && a > 1) {
					tile_icons = data_get_texture("icons2x.k");
					tile       = 100;
				}

				if (base_drag_sound != NULL && tab_sounds_drag_pos == i) {
					ui_fill(-1, -2, 2, imgw_val + 4, g_theme->HIGHLIGHT_COL);
				}

				ui_state_t state = UI_STATE_IDLE;
				// if (g_project->_->sounds->buffer[i]->preview_ready) {
				// 	state = ui_image(img, 0xffffffff, -1.0);
				// }
				// else {
				g_ui->image_scroll_align = false;
				state                    = ui_sub_image(tile_icons, -1, imgw, tile * 7, tile * 9, tile, tile);
				g_ui->image_scroll_align = true;
				asset_tray_ring_draw(META_CATEGORY_SOUND, sound, uix, uiy, -1, -1, w + 2, w + 2);
				// }

				if (state == UI_STATE_HOVERED && base_drag_sound != NULL && string_equals(search, "")) {
					tab_sounds_drag_pos = (mouse_x > uix + g_ui->_window_x + imgw_val / 2.0) ? i + 1 : i;
					drag_pos_set        = true;
				}

				if (state == UI_STATE_STARTED) {
					bool          can_drag;
					slot_sound_t *primary = asset_tray_press(META_CATEGORY_SOUND, sound, filtered, &can_drag);
					if (g_context->sound != primary) {
						_tab_sounds_draw_i = array_index_of(g_project->_->sounds, primary);
						sys_notify_on_next_frame(&tab_sounds_draw_select_sound, NULL);
					}
					if (can_drag) {
						bool double_click = asset_tray_drag_begin(uix, uiy);
						base_drag_sound   = sound;
						if (double_click) {
							ui_base_show_2d_view(VIEW_2D_TYPE_SOUND);
							base_drag_sound  = NULL;
							base_is_dragging = false;
						}
					}
				}
				if (g_ui->is_hovered && g_ui->input_released_r) {
					asset_selection_context(META_CATEGORY_SOUND, sound);
					_tab_sounds_draw_i = i;
					if (g_context->sound != sound) {
						sys_notify_on_next_frame(&tab_sounds_draw_select_sound, NULL);
					}
					sys_notify_on_next_frame(&tab_sounds_draw_context_menu, NULL);
				}
				if (g_ui->is_hovered) {
					// if (img == NULL) {
					// _tab_sounds_draw_i = i;
					// sys_notify_on_next_frame(&tab_sounds_draw_make_font_preview, NULL);
					// }
					// else {
					ui_tooltip_image(img, 0);
					ui_tooltip(g_project->_->sounds->buffer[i]->name);
					// }
				}

				if (g_config->show_asset_names) {
					g_ui->_y += slotw * 0.9 + (a - 1) * 5 * UI_SCALE();
					ui_base_asset_name(g_project->_->sounds->buffer[i]->name, uix, imgw);
					if (g_ui->is_hovered) {
						ui_tooltip(g_project->_->sounds->buffer[i]->name);
					}
					g_ui->_y -= slotw * 0.9 + (a - 1) * 5 * UI_SCALE();
					if (fi == filtered->length - 1) {
						g_ui->_y += j == num - 1 ? imgw : imgw + UI_ELEMENT_H() + UI_ELEMENT_OFFSET();
					}
				}
			}

			g_ui->_y += 6;
		}

		if (base_drag_sound != NULL && tab_sounds_drag_pos == g_project->_->sounds->length) {
			g_ui->_x = uix;
			g_ui->_y = uiy;
			ui_fill(imgw_val + 1, -2, 2, imgw_val + 4, g_theme->HIGHLIGHT_COL);
		}

		asset_tray_end(META_CATEGORY_SOUND);

		if (!drag_pos_set) {
			tab_sounds_drag_pos = -1;
		}

		bool in_focus = g_ui->input_x > g_ui->_window_x && g_ui->input_x < g_ui->_window_x + g_ui->_window_w && g_ui->input_y > g_ui->_window_y &&
		                g_ui->input_y < g_ui->_window_y + g_ui->_window_h;
		if (in_focus && g_ui->is_delete_down && g_project->_->sounds->length > 1 && !string_equals(g_context->sound->file, "")) {
			g_ui->is_delete_down = false;
			tab_sounds_delete_selected();
		}
		if (in_focus) {
			i32 i = array_index_of(g_project->_->sounds, g_context->sound);
			if (g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_UP) {
				if (i > 0) {
					_tab_sounds_draw_i = i - 1;
					sys_notify_on_next_frame(&tab_sounds_draw_select_sound, NULL);
				}
			}
			if (g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_DOWN) {
				if (i < g_project->_->sounds->length - 1) {
					_tab_sounds_draw_i = i + 1;
					sys_notify_on_next_frame(&tab_sounds_draw_select_sound, NULL);
				}
			}
		}
	}
}

void tab_sounds_accept_sound_drop(slot_sound_t *sound) {
	if (tab_sounds_drag_pos == -1) {
		return;
	}

	any_array_t *moving = asset_selection_drag_items(META_CATEGORY_SOUND, sound, true);
	asset_selection_reorder(g_project->_->sounds, moving, tab_sounds_drag_pos, NULL);
}
