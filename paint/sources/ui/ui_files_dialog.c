
#include "../global.h"

static char           *_ui_files_dialog_path             = NULL;
static char           *_ui_files_dialog_filename         = NULL;
static char           *_ui_files_dialog_filters          = NULL;
static bool            _ui_files_dialog_is_save          = false;
static void          (*_ui_files_dialog_done)(char *)    = NULL;
static string_array_t *_ui_files_dialog_entries          = NULL;
static i32_array_t    *_ui_files_dialog_is_dir           = NULL;
static bool            _ui_files_dialog_dirty            = true;
static i32             _ui_files_dialog_selected         = -1;
static i32             _ui_files_dialog_num_cols         = 1;
static bool            _ui_files_dialog_scroll_pending   = false;
static char           *_ui_files_dialog_select_pending   = NULL;
static f32             _ui_files_dialog_last_click_time  = 0.0;
static i32             _ui_files_dialog_last_click_index = -1;

static bool ui_files_dialog_matches_filter(const char *f, const char *filters) {
	if (filters == NULL || filters[0] == '\0') {
		return true;
	}
	const char *dot = strrchr(f, '.');
	if (dot == NULL || dot == f || dot[1] == '\0') {
		return false;
	}
	const char *ext     = dot + 1;
	size_t      ext_len = strlen(ext);
	const char *p       = filters;
	while (*p != '\0') {
		const char *end = p;
		while (*end != '\0' && *end != ',' && *end != ';') {
			++end;
		}
		if ((size_t)(end - p) == ext_len) {
			bool match = true;
			for (size_t i = 0; i < ext_len; ++i) {
				if (tolower((unsigned char)p[i]) != tolower((unsigned char)ext[i])) {
					match = false;
					break;
				}
			}
			if (match) {
				return true;
			}
		}
		p = (*end != '\0') ? end + 1 : end;
	}
	return false;
}

static void ui_files_dialog_set_path(char *new_path) {
	_ui_files_dialog_path      = string_copy(new_path);
	_ui_files_dialog_dirty     = true;
	_ui_files_dialog_selected  = -1;
	ui_box_hwnd->scroll_offset = 0;
	ui_box_hwnd->redraws       = 2;
}

static void ui_files_dialog_go_up() {
	i32 sep = string_last_index_of(_ui_files_dialog_path, PATH_SEP);
	if (sep < 0) {
		return;
	}
	_ui_files_dialog_select_pending = string_copy(substring(_ui_files_dialog_path, sep + 1, string_length(_ui_files_dialog_path)));
	_ui_files_dialog_scroll_pending = true;
	if (sep == 0) {
		ui_files_dialog_set_path(PATH_SEP);
	}
	else {
		char *parent = substring(_ui_files_dialog_path, 0, sep);
#ifdef IRON_WINDOWS
		if (string_length(parent) == 2 && string_equals(char_at(parent, 1), ":")) {
			parent = string("%s%s", parent, PATH_SEP);
		}
#endif
		ui_files_dialog_set_path(parent);
	}
}

static void ui_files_dialog_refresh() {
	_ui_files_dialog_dirty   = false;
	_ui_files_dialog_entries = any_array_create_from_raw((void *[]){}, 0);
	_ui_files_dialog_is_dir  = i32_array_create(0);
	if (_ui_files_dialog_path == NULL || !iron_is_directory(_ui_files_dialog_path)) {
		return;
	}
	string_array_t *all = file_read_directory(_ui_files_dialog_path);
	for (i32 i = 0; i < all->length; ++i) {
		char *f = all->buffer[i];
		if (f == NULL || f[0] == '\0' || f[0] == '.') {
			continue;
		}
		bool is_dir = iron_is_directory(path_join(_ui_files_dialog_path, f));
		if (!is_dir && !ui_files_dialog_matches_filter(f, _ui_files_dialog_filters)) {
			continue;
		}
		any_array_push(_ui_files_dialog_entries, f);
		i32_array_push(_ui_files_dialog_is_dir, is_dir ? 1 : 0);
	}
	if (_ui_files_dialog_select_pending != NULL) {
		_ui_files_dialog_selected = -1;
		for (i32 i = 0; i < _ui_files_dialog_entries->length; ++i) {
			if (string_equals(_ui_files_dialog_entries->buffer[i], _ui_files_dialog_select_pending)) {
				_ui_files_dialog_selected = i;
				break;
			}
		}
		_ui_files_dialog_select_pending = NULL;
	}
}

static void ui_files_dialog_confirm() {
	char *dir = _ui_files_dialog_path != NULL ? _ui_files_dialog_path : ui_files_default_path;
	i32   len = string_length(dir);
	if (len > 1 && string_equals(char_at(dir, len - 1), PATH_SEP)) {
#ifdef IRON_WINDOWS
		if (!(len == 3 && string_equals(char_at(dir, 1), ":")))
#endif
		{
			dir = substring(dir, 0, len - 1);
		}
	}

	void (*done)(char *) = _ui_files_dialog_done;
	ui_files_path        = string_copy(dir);
	ui_files_filename    = string_copy(_ui_files_dialog_filename);
	char *result         = _ui_files_dialog_is_save ? ui_files_path : string_copy(path_join(dir, _ui_files_dialog_filename));
	ui_box_hide_internal();
	if (done != NULL) {
		done(result);
	}
}

static void ui_files_dialog_draw() {
	if (_ui_files_dialog_dirty) {
		ui_files_dialog_refresh();
	}

	ui_begin_sticky();

	// Row 1: Up + Path
	ui_row(f32_array_create_from_raw_tmp((f32[]){0.08, 0.92}, 2));

	i32  sep    = string_last_index_of(_ui_files_dialog_path, PATH_SEP);
	bool can_up = sep > 0 || (sep == 0 && string_length(_ui_files_dialog_path) > 1);
#ifdef IRON_WINDOWS
	can_up = can_up && !(string_length(_ui_files_dialog_path) == 3 && string_equals(char_at(_ui_files_dialog_path, 1), ":"));
#endif
	g_ui->enabled = can_up;
	if (ui_icon_button("", ICON_CHEVRON_LEFT, UI_ALIGN_CENTER)) {
		ui_files_dialog_go_up();
	}
	g_ui->enabled = true;
	if (g_ui->is_hovered) {
		ui_tooltip(tr("Previous folder"));
	}

	ui_text_input(&_ui_files_dialog_path, tr("Path"), UI_ALIGN_LEFT, true, false);
	bool path_changed = ui_item_changed();
	if (path_changed && iron_is_directory(_ui_files_dialog_path)) {
		ui_files_dialog_set_path(_ui_files_dialog_path);
	}

	ui_end_sticky();

	f32  footer_h     = UI_ELEMENT_H() + UI_ELEMENT_OFFSET() + 8 * UI_SCALE();
	f32  footer_y     = g_ui->_window_h - footer_h;
	bool in_footer    = g_ui->input_y >= g_ui->_window_y + footer_y;
	bool prev_enabled = g_ui->input_enabled;
	draw_scissor(0, g_ui->window_header_h, g_ui->_window_w, footer_y - g_ui->window_header_h);
	if (in_footer) {
		g_ui->input_enabled = false;
	}

	// Icon grid matching ui_files_file_browser
	gpu_texture_t *icons      = resource_get("icons.k");
	rect_t        *folder     = resource_tile50(icons, ICON_FOLDER_FULL);
	rect_t        *file       = resource_tile50(icons, ICON_FILE);
	rect_t        *cube       = resource_tile50(icons, ICON_CUBE);
	gpu_texture_t *tile_icons = icons;
	if (g_config->large_asset_previews && g_config->window_scale <= 1) {
		tile_icons      = data_get_texture("icons2x.k");
		rect_t *rects[] = {folder, file, cube};
		for (i32 i = 0; i < 3; ++i) {
			rects[i]->x *= 2;
			rects[i]->y *= 2;
			rects[i]->w *= 2;
			rects[i]->h *= 2;
		}
	}

	f32 a     = ui_base_asset_scale();
	i32 slotw = math_floor(70 * a * UI_SCALE());
	i32 num   = math_floor(g_ui->_w / (float)slotw);
	if (num < 1) {
		num = 1;
	}
	_ui_files_dialog_num_cols = num;

	i32  selected_row = _ui_files_dialog_selected >= 0 ? _ui_files_dialog_selected / num : -1;
	f32  selected_top = 0.0;
	bool confirmed    = false;

	g_ui->_y += 4;
	if (_ui_files_dialog_entries != NULL) {
		i32 total_rows = math_floor(math_ceil(_ui_files_dialog_entries->length / (float)num));
		for (i32 row = 0; row < total_rows; ++row) {
			f32_array_t *ar = f32_array_create_from_raw((f32[]){}, 0);
			for (i32 i = 0; i < num * 2; ++i) {
				f32_array_push(ar, 1 / (float)num);
			}
			ui_row(ar);
			if (row > 0) {
				g_ui->_y += UI_ELEMENT_OFFSET() * 14.0 + (a - 1) * 52.5 * UI_SCALE();
			}
			if (row == selected_row) {
				selected_top = g_ui->_y;
			}

			bool changed = false;
			for (i32 j = 0; j < num; ++j) {
				i32 i = j + row * num;
				if (i >= _ui_files_dialog_entries->length) {
					ui_end_element_of_size(slotw);
					ui_end_element_of_size(slotw);
					continue;
				}

				char   *f         = _ui_files_dialog_entries->buffer[i];
				f32     _x        = g_ui->_x;
				bool    is_folder = _ui_files_dialog_is_dir->buffer[i] != 0;
				rect_t *rect      = is_folder ? folder : (path_is_mesh(f) ? cube : file);
				i32     col       = rect == file ? g_theme->LABEL_COL : base_darker(g_theme->LABEL_COL, 0x00202020);
				if (_ui_files_dialog_selected == i) {
					col = g_theme->HIGHLIGHT_COL;
				}

				f32 off = g_ui->_w / 2.0 - 25 * a * UI_SCALE();
				g_ui->_x += off;
				ui_state_t state = ui_sub_image(tile_icons, col, 50 * a * UI_SCALE(), rect->x, rect->y, rect->w, rect->h);

				if (state == UI_STATE_STARTED) {
					bool dbl_click                    = (_ui_files_dialog_last_click_index == i && sys_time() - _ui_files_dialog_last_click_time < 0.35);
					_ui_files_dialog_selected         = i;
					_ui_files_dialog_last_click_index = i;
					_ui_files_dialog_last_click_time  = sys_time();
					if (!is_folder) {
						_ui_files_dialog_filename = string_copy(f);
					}
					if (dbl_click) {
						if (is_folder) {
							ui_files_dialog_set_path(path_join(_ui_files_dialog_path, f));
							changed = true;
						}
						else {
							confirmed = true;
							changed   = true;
						}
					}
				}

				// 2-line centered label
				g_ui->_x = _x;
				g_ui->_y += slotw * 0.75;
				char *label0 = f;
				char *label1 = "";
				while (string_length(label0) > 0 && draw_string_width(g_font, g_ui->font_size, label0) > g_ui->_w - 6) {
					label1 = string_tmp("%c%s", label0[string_length(label0) - 1], label1);
					label0 = string_tmp("%.*s", string_length(label0) - 1, label0);
				}
				if (!string_equals(label1, "")) {
					g_ui->current_ratio--;
				}
				ui_text(label0, UI_ALIGN_CENTER, 0x00000000);
				if (g_ui->is_hovered) {
					ui_tooltip(f);
				}
				if (!string_equals(label1, "")) {
					g_ui->_x = _x;
					g_ui->_y += draw_font_height(g_font, g_ui->font_size);
					ui_text(label1, UI_ALIGN_CENTER, 0x00000000);
					if (g_ui->is_hovered) {
						ui_tooltip(f);
					}
					g_ui->_y -= draw_font_height(g_font, g_ui->font_size);
				}
				g_ui->_y -= slotw * 0.75;

				if (changed) {
					break;
				}
			}
			if (changed) {
				break;
			}
		}
		g_ui->_y += slotw * 0.8;
	}
	g_ui->_y += footer_h;
	g_ui->input_enabled = prev_enabled;

	if (confirmed) {
		ui_files_dialog_confirm();
		return;
	}

	// Scroll keyboard selection into view
	if (_ui_files_dialog_scroll_pending && selected_row >= 0) {
		f32          selected_bot = selected_top + slotw * 0.75 + UI_ELEMENT_H() + UI_ELEMENT_OFFSET() + draw_font_height(g_font, g_ui->font_size);
		ui_window_t *handle       = g_ui->current_window;
		if (selected_row == 0) {
			handle->scroll_offset = 0;
			handle->redraws       = 2;
		}
		else if (selected_top < g_ui->window_header_h) {
			handle->scroll_offset += g_ui->window_header_h - selected_top;
			handle->redraws = 2;
		}
		else if (selected_bot > footer_y) {
			handle->scroll_offset -= selected_bot - footer_y;
			handle->redraws = 2;
		}
	}
	_ui_files_dialog_scroll_pending = false;

	// Pinned bottom bar: Filename / selection info + Cancel + Open/Save
	f32 content_end_y   = g_ui->_y;
	g_ui->ratios        = NULL;
	g_ui->current_ratio = -1;
	gpu_disable_scissor();
	g_ui->scissor = false;

	draw_set_color(g_theme->WINDOW_BG_COL);
	draw_filled_rect(0, footer_y, g_ui->_window_w, footer_h);
	draw_set_color(g_theme->SEPARATOR_COL);
	draw_filled_rect(0, footer_y, g_ui->_window_w, 1);

	g_ui->_x = 0;
	g_ui->_y = footer_y + 4 * UI_SCALE();
	g_ui->_w = g_ui->_window_w - (g_ui->current_window->scroll_enabled ? UI_SCROLL_W() : 0);

	ui_row(f32_array_create_from_raw_tmp((f32[]){0.64, 0.18, 0.18}, 3));
	if (_ui_files_dialog_is_save) {
		ui_text_input(&_ui_files_dialog_filename, tr("File"), UI_ALIGN_LEFT, true, false);
	}
	else {
		char *info = (_ui_files_dialog_filename != NULL && !string_equals(_ui_files_dialog_filename, ""))
		                 ? _ui_files_dialog_filename
		                 : (!string_equals(_ui_files_dialog_filters, "") ? _ui_files_dialog_filters : "");
		ui_text(info, UI_ALIGN_LEFT, 0x00000000);
	}
	if (ui_icon_button(tr("Cancel"), ICON_CLOSE, UI_ALIGN_CENTER)) {
		ui_box_hide();
	}
	bool sel_is_file = _ui_files_dialog_selected >= 0 && _ui_files_dialog_entries != NULL && _ui_files_dialog_selected < _ui_files_dialog_entries->length &&
	                   _ui_files_dialog_is_dir->buffer[_ui_files_dialog_selected] == 0;
	bool can_confirm = _ui_files_dialog_is_save ? (_ui_files_dialog_filename != NULL && !string_equals(_ui_files_dialog_filename, "")) : sel_is_file;
	g_ui->enabled    = can_confirm;
	char *ok_label   = _ui_files_dialog_is_save ? tr("Save") : tr("Open");
	if (ui_icon_button(ok_label, ICON_CHECK, UI_ALIGN_CENTER) && can_confirm) {
		g_ui->enabled = true;
		g_ui->_y      = content_end_y;
		ui_files_dialog_confirm();
		return;
	}
	g_ui->enabled = true;
	g_ui->_y      = content_end_y;

	// Keyboard navigation matching tab_browser
	if (!g_ui->is_typing && !path_changed) {
		i32 count = _ui_files_dialog_entries != NULL ? _ui_files_dialog_entries->length : 0;
		if (g_ui->is_key_pressed && count > 0) {
			i32 dx = 0, dy = 0;
			if (g_ui->key_code == KEY_CODE_LEFT)
				dx = -1;
			else if (g_ui->key_code == KEY_CODE_RIGHT)
				dx = 1;
			else if (g_ui->key_code == KEY_CODE_UP)
				dy = -1;
			else if (g_ui->key_code == KEY_CODE_DOWN)
				dy = 1;
			if (dx != 0 || dy != 0) {
				_ui_files_dialog_scroll_pending = true;
				if (_ui_files_dialog_selected < 0) {
					_ui_files_dialog_selected = 0;
				}
				else {
					i32 next = _ui_files_dialog_selected + dx + dy * _ui_files_dialog_num_cols;
					if (next >= 0 && next < count) {
						_ui_files_dialog_selected = next;
					}
				}
				if (_ui_files_dialog_is_dir->buffer[_ui_files_dialog_selected] == 0) {
					_ui_files_dialog_filename = string_copy(_ui_files_dialog_entries->buffer[_ui_files_dialog_selected]);
				}
			}
			else if (g_ui->key_code >= KEY_CODE_A && g_ui->key_code <= KEY_CODE_Z && !g_ui->is_ctrl_down && !g_ui->is_alt_down) {
				char c = 'a' + (g_ui->key_code - KEY_CODE_A);
				for (i32 i = 0; i < count; ++i) {
					if (tolower((unsigned char)_ui_files_dialog_entries->buffer[i][0]) == c) {
						_ui_files_dialog_selected       = i;
						_ui_files_dialog_scroll_pending = true;
						if (_ui_files_dialog_is_dir->buffer[i] == 0) {
							_ui_files_dialog_filename = string_copy(_ui_files_dialog_entries->buffer[i]);
						}
						break;
					}
				}
			}
		}
		if (g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_BACKSPACE && can_up) {
			ui_files_dialog_go_up();
		}
		if (g_ui->is_return_down) {
			if (_ui_files_dialog_selected >= 0 && _ui_files_dialog_selected < count && _ui_files_dialog_is_dir->buffer[_ui_files_dialog_selected] != 0) {
				ui_files_dialog_set_path(path_join(_ui_files_dialog_path, _ui_files_dialog_entries->buffer[_ui_files_dialog_selected]));
			}
			else if (can_confirm) {
				ui_files_dialog_confirm();
			}
		}
	}
}

void ui_files_dialog_show(char *filters, bool is_save, void (*files_done)(char *)) {
	if (_ui_files_dialog_path == NULL || !iron_is_directory(_ui_files_dialog_path)) {
		if (ui_files_path != NULL && !string_equals(ui_files_path, "") && !string_equals(ui_files_path, PATH_SEP) && iron_is_directory(ui_files_path)) {
			_ui_files_dialog_path = string_copy(ui_files_path);
		}
		else {
#ifdef IRON_WINDOWS
			char *home = getenv("USERPROFILE");
#else
			char *home = getenv("HOME");
#endif
			if (home != NULL && iron_is_directory(home)) {
				_ui_files_dialog_path = string_copy(home);
			}
			else {
				_ui_files_dialog_path = string_copy(ui_files_default_path);
			}
		}
	}
	_ui_files_dialog_filters          = string_copy(filters != NULL ? filters : "");
	_ui_files_dialog_is_save          = is_save;
	_ui_files_dialog_done             = files_done;
	_ui_files_dialog_filename         = is_save ? string_copy(ui_files_filename != NULL && !string_equals(ui_files_filename, "") ? ui_files_filename : tr("untitled")) : "";
	_ui_files_dialog_dirty            = true;
	_ui_files_dialog_selected         = -1;
	_ui_files_dialog_last_click_index = -1;
	ui_box_hwnd->scroll_offset        = 0;
	ui_box_show_custom(&ui_files_dialog_draw, 720, 480, NULL, true, is_save ? tr("Save File") : tr("Open File"));
	iron_delay_idle_sleep();
	base_redraw_ui();
}
