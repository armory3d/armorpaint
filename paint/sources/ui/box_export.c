
#include "../global.h"

bool                     _box_export_bake_material;
export_preset_texture_t *_box_export_t;
i32                      _box_export_tab            = 0;
char                    *box_export_new_preset_name = "new_preset";
char                    *box_export_preset_template = "{\
\"textures\": [\
	{ \"name\": \"base\", \"channels\": [\"base_r\", \"base_g\", \"base_b\", \"1.0\"], \"color_space\": \"linear\" }\
]\
}\
";

void box_export_tab_export_textures_run(void *_) {
	if (g_context->export_padding) {
		i32 _dilate_radius      = g_config->dilate_radius;
		g_config->dilate_radius = 256;
		slot_layer_t *_layer    = g_context->layer;
		for (i32 i = 0; i < g_project->_->layers->length; ++i) {
			g_context->layer = g_project->_->layers->buffer[i];
			render_path_paint_dilate(true, true);
		}
		g_context->layer        = _layer;
		g_config->dilate_radius = _dilate_radius;
	}

	export_texture_run(g_context->texture_export_path, _box_export_bake_material);
}

void box_export_tab_export_textures_path_picked(char *path) {
	g_context->texture_export_path = string_copy(path);
#if defined(IRON_ANDROID) || defined(IRON_IOS)
	console_toast(tr("Exporting textures"));
#endif
	sys_notify_on_next_frame(&box_export_tab_export_textures_run, NULL);
}

void box_export_tab_export_textures_on_next_frame(void *_) {
	layers_set_bits();
}

void box_export_tab_export_textures(char *title, bool bake_material) {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(&box_export_tab, title, tab_vertical, -1, false)) {

		ui_row2();

		string_array_t *base_res_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        "2048",
		        "4096",
		        "8192",
		        "16384",
		        tr("Custom"),
		    },
		    5);

		ui_combo(&base_res, base_res_combo, tr("Resolution"), true, UI_ALIGN_LEFT, true);
		if (ui_item_changed()) {
			config_set_texture_res(base_res);
			layers_on_resized();
		}

#if defined(IRON_ANDROID) || defined(IRON_IOS)
		string_array_t *base_bits_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        "8bit",
		    },
		    1);
#else
		string_array_t *base_bits_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        "8bit",
		        "16bit",
		    },
		    2);
#endif

		ui_combo(&base_bits, base_bits_combo, tr("Color"), true, UI_ALIGN_LEFT, true);
		if (ui_item_changed()) {
			sys_notify_on_next_frame(&box_export_tab_export_textures_on_next_frame, NULL);
		}

		if (base_res == TEXTURE_RES_CUSTOM) {
			static bool res_was_changed = false;
			ui_row2();
			ui_slider(&base_res_x, tr("Width"), 1, 16384, false, 1, true, UI_ALIGN_RIGHT, true);
			bool res_changed = ui_item_changed();
			ui_slider(&base_res_y, tr("Height"), 1, 16384, false, 1, true, UI_ALIGN_RIGHT, true);
			res_changed |= ui_item_changed();
			if (res_was_changed && !g_ui->input_down) {
				res_was_changed = false;
				layers_on_resized();
			}
			if (res_changed) {
				res_was_changed = true;
			}
		}

		ui_row2();
		if (base_bits == TEXTURE_BITS_BITS8) {
			string_array_t *format_combo = any_array_create_from_raw_tmp(
			    (void *[]){
			        "png",
			        "jpg",
			    },
			    2);
			ui_combo((int *)&g_context->format_type, format_combo, tr("Format"), true, UI_ALIGN_LEFT, true);
		}
		else {
			string_array_t *format_combo = any_array_create_from_raw_tmp(
			    (void *[]){
			        "exr",
			    },
			    1);
			ui_combo((int *)&g_context->format_type, format_combo, tr("Format"), true, UI_ALIGN_LEFT, true);
		}

		g_ui->enabled = g_context->format_type == TEXTURE_LDR_FORMAT_JPG && base_bits == TEXTURE_BITS_BITS8;

		ui_slider(&g_context->format_quality, tr("Quality"), 0.0, 100.0, true, 1, true, UI_ALIGN_RIGHT, true);

		g_ui->enabled = true;

		ui_row2();
		g_ui->enabled                       = !bake_material;
		string_array_t *layers_export_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        tr("Visible"),
		        tr("Selected"),
		        tr("Per Object"),
		        tr("Per Udim Tile"),
		    },
		    4);
		ui_combo((int *)&g_context->layers_export, layers_export_combo, tr("Layers"), true, UI_ALIGN_LEFT, true);
		g_ui->enabled = true;

		ui_combo(&box_export_preset_index, box_export_files, tr("Preset"), true, UI_ALIGN_LEFT, true);
		if (ui_item_changed()) {
			box_export_preset = NULL;
		}

		ui_row2();

		string_array_t *layers_destination_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        tr("Disk"),
		        tr("Pack into Project"),
		    },
		    2);
		ui_combo((int *)&g_context->layers_destination, layers_destination_combo, tr("Destination"), true, UI_ALIGN_LEFT, true);

		ui_check(&g_context->export_padding, tr("Padding"), "");

		if (bake_material) {
			ui_check(&g_context->bake_create_material, tr("Create Baked Material"), "");
		}

		ui_row2();
		if (ui_icon_button(tr("Cancel"), ICON_CLOSE, UI_ALIGN_CENTER)) {
			ui_box_hide();
		}
		if (ui_icon_button(tr("Export"), ICON_CHECK, UI_ALIGN_CENTER)) {
			ui_box_hide();
			if (g_context->layers_destination == EXPORT_DESTINATION_PACK_INTO_PROJECT) {
				_box_export_bake_material      = bake_material;
				g_context->texture_export_path = "/";
				sys_notify_on_next_frame(&box_export_tab_export_textures_run, NULL);
			}
			else {
				char *filters             = base_bits != TEXTURE_BITS_BITS8 ? "exr" : g_context->format_type == TEXTURE_LDR_FORMAT_PNG ? "png" : "jpg";
				_box_export_bake_material = bake_material;
#ifdef IRON_WASM
				// Browsers pick a folder only, the textures are prefixed with the project name
				char *name = ui_files_filename != NULL && !string_equals(ui_files_filename, "") ? ui_files_filename : tr("untitled");
				if (string_index_of(name, ".") > 0) {
					name = substring(name, 0, string_last_index_of(name, "."));
				}
				ui_files_filename = string_copy(name);
				char *folder      = iron_folder_dialog(ui_files_filename);
				if (folder != NULL) {
					box_export_tab_export_textures_path_picked(folder);
				}
#else
				ui_files_show(filters, true, false, &box_export_tab_export_textures_path_picked);
#endif
			}
		}
		if (g_ui->is_hovered) {
			char *key = any_map_get(g_keymap, "file_export_textures");
			char *tip = string_tmp("%s (%s)", tr("Export texture files"), key);
			ui_tooltip(tip);
		}
	}
}

char *box_export_preset_to_json(export_preset_t *p) {
	json_encode_begin();
	json_encode_begin_array("textures");
	for (i32 i = 0; i < p->textures->length; ++i) {
		json_encode_begin_object();
		json_encode_string("name", p->textures->buffer[i]->name);
		json_encode_string_array("channels", p->textures->buffer[i]->channels);
		json_encode_string("color_space", p->textures->buffer[i]->color_space);
		json_encode_end_object();
	}
	json_encode_end_array();
	return json_encode_end();
}

void box_export_save_preset() {
	if (box_export_preset_index < 0 || box_export_preset_index >= box_export_files->length) {
		return; // Fallback preset has no file
	}
	char *name = box_export_files->buffer[box_export_preset_index];
	if (string_equals(name, "generic")) {
		return; // generic is const
	}
	char *path = string("%s%sexport_presets%s%s.json", path_data(), PATH_SEP, PATH_SEP, name);
	iron_file_save_bytes(path, sys_string_to_buffer(box_export_preset_to_json(box_export_preset)), 0);
}

void box_export_tab_presets_menu_draw() {
	if (ui_menu_button(tr("Delete"), "", ICON_DELETE)) {
		array_remove(box_export_preset->textures, _box_export_t);
		box_export_save_preset();
	}
}

void box_export_fetch_presets() {
	box_export_files = file_read_directory(string("%s%sexport_presets", path_data(), PATH_SEP));
	for (i32 i = 0; i < box_export_files->length; ++i) {
		char *s                     = box_export_files->buffer[i];
		box_export_files->buffer[i] = substring(s, 0, string_length(s) - 5); // Strip .json
	}
}

void box_export_tab_presets_import(char *path) {
	path = string_copy(to_lower_case(path));
	if (ends_with(path, ".json")) {
		char *filename = substring(path, string_last_index_of(path, PATH_SEP) + 1, string_length(path));
		char *dst_path = string("%s%sexport_presets%s%s", path_data(), PATH_SEP, PATH_SEP, filename);
		file_copy(path, dst_path); // Copy to presets folder
		box_export_fetch_presets();
		box_export_preset       = NULL;
		box_export_preset_index = string_array_index_of(box_export_files, substring(filename, 0, string_length(filename) - 5)); // Strip .json
		console_info(string("%s %s", tr("Preset imported:"), filename));
	}
	else {
		console_error(strings_unknown_asset_format());
	}
}

void box_export_new_preset(char *name) {
	if (!ends_with(name, ".json")) {
		name = string("%s.json", name);
	}
	char *path = string("%s%sexport_presets%s%s", path_data(), PATH_SEP, PATH_SEP, name);
	iron_file_save_bytes(path, sys_string_to_buffer(box_export_preset_template), 0);
}

void box_export_tab_presets_new_box() {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(&_box_export_tab, tr("New Preset"), tab_vertical, -1, false)) {
		ui_row2();
		char *preset_name = ui_text_input(&box_export_new_preset_name, tr("Name"), UI_ALIGN_LEFT, true, false);
		if (ui_icon_button(tr("OK"), ICON_CHECK, UI_ALIGN_CENTER) || g_ui->is_return_down) {
			box_export_new_preset(preset_name);
			box_export_fetch_presets();
			box_export_preset       = NULL;
			box_export_preset_index = string_array_index_of(box_export_files, preset_name);
			ui_box_hide();
			box_export_tab = 1; // Presets
			box_export_show_textures();
		}
	}
}

void box_export_parse_preset() {
	buffer_t *blob = NULL;
	char     *file = NULL;
	if (box_export_preset_index >= 0 && box_export_preset_index < box_export_files->length) {
		file = string("export_presets/%s.json", box_export_files->buffer[box_export_preset_index]);
		blob = data_get_blob(file);
	}
	if (blob == NULL) {
		box_export_preset = json_parse(box_export_preset_template);
		return;
	}
	box_export_preset = json_parse(sys_buffer_to_string(blob));
	data_delete_blob(file);
}

void box_export_tab_presets() {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(&box_export_tab, tr("Presets"), tab_vertical, -1, false)) {

		f32_array_t *row = f32_array_create_from_raw_tmp(
		    (f32[]){
		        3 / 5.0,
		        1 / 5.0,
		        1 / 5.0,
		    },
		    3);
		ui_row(row);

		ui_combo(&box_export_preset_index, box_export_files, tr("Preset"), false, UI_ALIGN_LEFT, true);
		if (ui_item_changed()) {
			box_export_preset = NULL;
		}

		if (ui_icon_button(tr("New"), ICON_PLUS, UI_ALIGN_CENTER)) {
			ui_box_show_custom(&box_export_tab_presets_new_box, 400, 200, NULL, true, "");
		}

		if (ui_icon_button(tr("Import"), ICON_IMPORT, UI_ALIGN_CENTER)) {
			ui_files_show("json", false, false, &box_export_tab_presets_import);
		}

		if (box_export_preset == NULL) {
			box_export_parse_preset();
		}

		// Texture list
		ui_separator(10, false);
		ui_row6();
		ui_text(tr("Texture"), UI_ALIGN_LEFT, 0x00000000);
		ui_text(tr("R"), UI_ALIGN_LEFT, 0x00000000);
		ui_text(tr("G"), UI_ALIGN_LEFT, 0x00000000);
		ui_text(tr("B"), UI_ALIGN_LEFT, 0x00000000);
		ui_text(tr("A"), UI_ALIGN_LEFT, 0x00000000);
		ui_text(tr("Color Space"), UI_ALIGN_LEFT, 0x00000000);
		g_ui->changed = false;
		for (i32 i = 0; i < box_export_preset->textures->length; ++i) {
			export_preset_texture_t *t = box_export_preset->textures->buffer[i];
			ui_row6();
			ui_text_input(&t->name, "", UI_ALIGN_LEFT, true, false);

			if (g_ui->is_hovered && g_ui->input_released_r) {
				_box_export_t = t;
				ui_menu_draw(&box_export_tab_presets_menu_draw, -1, -1);
			}

			// Combos edit an index, the id follows the stored string
			char *channel_labels[] = {tr("R"), tr("G"), tr("B"), tr("A")};
			for (i32 j = 0; j < 4; ++j) {
				i32 channel = string_array_index_of(box_export_channels, t->channels->buffer[j]);
				ui_set_next_id((ui_id_t)&t->channels->buffer[j]);
				ui_combo(&channel, box_export_channels, channel_labels[j], false, UI_ALIGN_LEFT, true);
				if (ui_item_changed()) {
					t->channels->buffer[j] = box_export_channels->buffer[channel];
				}
			}

			i32 space = string_array_index_of(box_export_color_spaces, t->color_space);
			ui_set_next_id((ui_id_t)&t->color_space);
			ui_combo(&space, box_export_color_spaces, tr("Color Space"), false, UI_ALIGN_LEFT, true);
			if (ui_item_changed()) {
				t->color_space = string_copy(box_export_color_spaces->buffer[space]);
			}
		}

		if (g_ui->changed) {
			box_export_save_preset();
		}

		row = f32_array_create_from_raw_tmp(
		    (f32[]){
		        1 / 6.0,
		    },
		    1);
		ui_row(row);
		if (ui_icon_button(tr("Add"), ICON_PLUS, UI_ALIGN_CENTER)) {
			export_preset_texture_t *tex = calloc(1, sizeof(export_preset_texture_t));
			tex->name                    = "base";
			tex->channels                = any_array_create_from_raw(
			    (void *[]){
			        "base_r",
			        "base_g",
			        "base_b",
			        "1.0",
			    },
			    4);
			tex->color_space = "linear";
			any_array_push(box_export_preset->textures, tex);
			box_export_save_preset();
		}
	}
}

void box_export_tab_atlases() {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(&box_export_tab, tr("Atlases"), tab_vertical, -1, false)) {
		if (g_project->atlas_objects == NULL || g_project->atlas_objects->length != g_project->_->paint_objects->length) {
			g_project->atlas_objects = i32_array_create_from_raw((i32[]){}, 0);
			g_project->atlas_names   = any_array_create_from_raw((void *[]){}, 0);
			for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
				i32_array_push(g_project->atlas_objects, 0);
				i32 i1 = i + 1;
				any_array_push(g_project->atlas_names, string("%s %s", tr("Atlas"), i32_to_string(i1)));
			}
		}
		for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
			ui_row2();
			ui_text(g_project->_->paint_objects->buffer[i]->base->name, UI_ALIGN_LEFT, 0x00000000);
			ui_combo(&g_project->atlas_objects->buffer[i], g_project->atlas_names, tr("Atlas"), false, UI_ALIGN_LEFT, true);
		}
	}
}

static void box_export_tab_export_mesh_run(void *path) {
	mesh_object_t_array_t *paint_objects;
	if (box_export_mesh == 0) {
		paint_objects = NULL;
	}
	else {
		mesh_object_t *po = g_project->_->paint_objects->buffer[box_export_mesh - 1];
		paint_objects     = any_array_create_from_raw(
		    (void *[]){
		        po,
		    },
		    1);
	}
	export_mesh_run(path, paint_objects);
}

void box_export_tab_export_mesh_path_picked(char *path) {
#if defined(IRON_ANDROID) || defined(IRON_IOS)
	char *f = sys_title();
#else
	char *f = ui_files_filename;
#endif
	if (string_equals(f, "")) {
		f = string_copy(tr("untitled"));
	}
#if defined(IRON_ANDROID) || defined(IRON_IOS)
	console_toast(tr("Exporting mesh"));
#endif
	sys_notify_on_next_frame(&box_export_tab_export_mesh_run, string("%s%s%s", path, PATH_SEP, f));
}

void box_export_tab_export_mesh(i32 *tab) {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(tab, tr("Export Mesh"), tab_vertical, -1, false)) {

		ui_row2();

#ifdef WITH_PLUGINS
		string_array_t *export_mesh_format_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        "obj",
		        "arm",
		        "glb",
		    },
		    3);
#else
		string_array_t *export_mesh_format_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        "obj",
		        "arm",
		    },
		    2);
#endif

		ui_combo((int *)&g_context->export_mesh_format, export_mesh_format_combo, tr("Format"), true, UI_ALIGN_LEFT, true);

		string_array_t *ar = any_array_create_from_raw(
		    (void *[]){
		        tr("All"),
		    },
		    1);
		for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
			mesh_object_t *p = g_project->_->paint_objects->buffer[i];
			any_array_push(ar, p->base->name);
		}
		ui_combo(&box_export_mesh, ar, tr("Meshes"), true, UI_ALIGN_LEFT, true);

		i32                    tris = 0;
		i32                    pos  = box_export_mesh;
		mesh_object_t_array_t *paint_objects;
		if (pos == 0) {
			paint_objects = g_project->_->paint_objects;
		}
		else {
			mesh_object_t *po = g_project->_->paint_objects->buffer[pos - 1];
			paint_objects     = any_array_create_from_raw(
			    (void *[]){
			        po,
			    },
			    1);
		}
		for (i32 i = 0; i < paint_objects->length; ++i) {
			mesh_object_t *po = paint_objects->buffer[i];
			tris += math_floor(po->data->index_array->length / 3.0);
		}
		ui_text(string_tmp("%s %s", i32_to_string(tris), tr("triangles")), UI_ALIGN_LEFT, 0x00000000);

		if (g_context->export_mesh_format == MESH_FORMAT_GLB) {
			ui_check(&g_context->export_mesh_embed_textures, tr("Embed Textures"), "");
		}

		ui_row2();
		if (ui_icon_button(tr("Cancel"), ICON_CLOSE, UI_ALIGN_CENTER)) {
			ui_box_hide();
		}
		if (ui_icon_button(tr("Export"), ICON_CHECK, UI_ALIGN_CENTER)) {
			ui_box_hide();
			ui_files_show(export_mesh_format_combo->buffer[g_context->export_mesh_format], true, false, &box_export_tab_export_mesh_path_picked);
		}
	}
}

void box_export_show_textures_box() {
	if (box_export_files == NULL) {
		box_export_fetch_presets();
		box_export_preset_index = string_array_index_of(box_export_files, "generic");
	}
	if (box_export_preset == NULL) {
		box_export_parse_preset();
	}

	box_export_tab_export_textures(tr("Export Textures"), false);
	box_export_tab_presets();

	box_export_tab_atlases();
#if defined(IRON_ANDROID) || defined(IRON_IOS)
	box_export_tab_export_mesh(&box_export_tab);
#endif
}

void box_export_show_textures() {
	ui_box_show_custom(&box_export_show_textures_box, 600, 400, NULL, true, tr("Export"));
}

void box_export_show_bake_material_box() {
	if (box_export_files == NULL) {
		box_export_fetch_presets();
		box_export_preset_index = string_array_index_of(box_export_files, "generic");
	}
	if (box_export_preset == NULL) {
		box_export_parse_preset();
	}

	box_export_tab_export_textures(tr("Bake to Textures"), true);
	box_export_tab_presets();
}

void box_export_show_bake_material() {
	ui_box_show_custom(&box_export_show_bake_material_box, 600, 400, NULL, true, tr("Export"));
}

void box_export_show_mesh_box() {
	box_export_tab_export_mesh(&_box_export_tab);
}

void box_export_show_mesh() {
	box_export_mesh = g_context->export_mesh_index;
	ui_box_show_custom(&box_export_show_mesh_box, 420, 260, NULL, true, tr("Export"));
}

static any_array_t *_box_export_slots = NULL;
static char        *_box_export_folder;

void box_export_show_material_export_on_next_frame(char *path) {
	export_arm_run_material(path);
}

void box_export_materials_on_next_frame(void *_) {
	for (i32 i = 0; i < _box_export_slots->length; ++i) {
		slot_material_t *m = _box_export_slots->buffer[i];
		if (array_index_of(g_project->_->materials, m) >= 0) {
			export_arm_material(m, asset_selection_unique_path(_box_export_folder, m->canvas->name, "arm", NULL));
		}
	}
}

void box_export_show_material_export(char *path) {
	if (_box_export_slots->length > 1) {
		_box_export_folder = string_copy(path);
		sys_notify_on_next_frame(&box_export_materials_on_next_frame, NULL);
		return;
	}
	char *f = ui_files_filename;
	if (string_equals(f, "")) {
		f = string_copy(tr("untitled"));
	}
	sys_notify_on_next_frame(&box_export_show_material_export_on_next_frame, string("%s%s%s", path, PATH_SEP, f));
}

void box_export_show_material_box() {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(&_box_export_tab, tr("Export Material"), tab_vertical, -1, false)) {
		ui_check(&g_context->pack_assets_on_export, tr("Pack Assets"), "");
		ui_check(&g_context->write_icon_on_export, tr("Export Icon"), "");
		ui_row2();
		if (ui_icon_button(tr("Cancel"), ICON_CLOSE, UI_ALIGN_CENTER)) {
			ui_box_hide();
		}
		if (ui_icon_button(tr("Export"), ICON_CHECK, UI_ALIGN_CENTER)) {
			ui_box_hide();
			ui_files_show("arm", true, false, &box_export_show_material_export);
		}
	}
}

void box_export_show_material(any_array_t *materials) {
	_box_export_slots = materials;
	ui_box_show_custom(&box_export_show_material_box, 400, 200, NULL, true, "");
}

void box_export_show_brush_export_on_next_frame(char *path) {
	export_arm_run_brush(path);
}

void box_export_brushes_on_next_frame(void *_) {
	for (i32 i = 0; i < _box_export_slots->length; ++i) {
		slot_brush_t *b = _box_export_slots->buffer[i];
		if (array_index_of(g_project->_->brushes, b) >= 0) {
			export_arm_brush(b, asset_selection_unique_path(_box_export_folder, b->canvas->name, "arm", NULL));
		}
	}
}

void box_export_show_brush_export(char *path) {
	if (_box_export_slots->length > 1) {
		_box_export_folder = string_copy(path);
		sys_notify_on_next_frame(&box_export_brushes_on_next_frame, NULL);
		return;
	}
	char *f = ui_files_filename;
	if (string_equals(f, ""))
		f = string_copy(tr("untitled"));
	sys_notify_on_next_frame(&box_export_show_brush_export_on_next_frame, string("%s%s%s", path, PATH_SEP, f));
}

void box_export_show_brush_box() {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(&_box_export_tab, tr("Export Brush"), tab_vertical, -1, false)) {
		ui_check(&g_context->pack_assets_on_export, tr("Pack Assets"), "");
		ui_check(&g_context->write_icon_on_export, tr("Export Icon"), "");
		ui_row2();
		if (ui_icon_button(tr("Cancel"), ICON_CLOSE, UI_ALIGN_CENTER)) {
			ui_box_hide();
		}
		if (ui_icon_button(tr("Export"), ICON_CHECK, UI_ALIGN_CENTER)) {
			ui_box_hide();
			ui_files_show("arm", true, false, &box_export_show_brush_export);
		}
	}
}

void box_export_show_brush(any_array_t *brushes) {
	_box_export_slots = brushes;
	ui_box_show_custom(&box_export_show_brush_box, 400, 200, NULL, true, "");
}

void box_export_show_player_box_path_picked(char *path) {
	char *f = ui_files_filename;
	if (string_equals(f, "")) {
		f = string_copy(tr("untitled"));
	}
	sys_notify_on_next_frame(&export_player_run, string("%s%s%s", path, PATH_SEP, f));
}

void box_export_show_player_box() {
	bool tab_vertical = g_config->touch_ui;
	if (ui_tab(&_box_export_tab, tr("Export Player"), tab_vertical, -1, false)) {

		string_array_t *export_player_target_combo = any_array_create_from_raw_tmp((void *[]){"Web", "Windows", "Linux", "MacOS"}, 4);
		ui_combo(&box_export_player_target, export_player_target_combo, tr("Target"), true, UI_ALIGN_LEFT, true);

		ui_row2();
		if (ui_icon_button(tr("Cancel"), ICON_CLOSE, UI_ALIGN_CENTER)) {
			ui_box_hide();
		}
		if (ui_icon_button(tr("Export"), ICON_CHECK, UI_ALIGN_CENTER)) {
			ui_box_hide();
#ifdef IRON_WASM
			char *folder = iron_folder_dialog(tr("player"));
			if (folder != NULL) {
				box_export_show_player_box_path_picked(folder);
			}
#else
			ui_files_show("", true, false, &box_export_show_player_box_path_picked);
#endif
		}
	}
}

void box_export_show_player() {
	ui_box_show_custom(&box_export_show_player_box, 420, 260, NULL, true, tr("Export"));
}
