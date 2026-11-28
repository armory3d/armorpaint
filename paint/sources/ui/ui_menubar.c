
#include "../global.h"

typedef enum {
	MENUBAR_CATEGORY_FILE     = 0,
	MENUBAR_CATEGORY_EDIT     = 1,
	MENUBAR_CATEGORY_VIEWPORT = 2,
	MENUBAR_CATEGORY_MODE     = 3,
	MENUBAR_CATEGORY_CAMERA   = 4,
	MENUBAR_CATEGORY_WINDOW   = 5,
	MENUBAR_CATEGORY_HELP     = 6,
} menubar_category_t;

typedef struct update_info {
	i32   version;
	char *version_name;
} update_info_t;

i32 ui_menubar_category                 = 0;
int ui_menubar_capture_screenshot_frame = 0;
i32 ui_menubar_about_line               = 0;

void ui_menubar_init() {
	ui_menubar_hwnd->layout        = UI_LAYOUT_HORIZONTAL;
	ui_menubar_split_hwnd->layout  = UI_LAYOUT_HORIZONTAL;
	ui_menubar_menu_handle->layout = UI_LAYOUT_HORIZONTAL;
}

// The menubar floats in the 3D view when the header is hidden, it is placed in front of the tab names otherwise
static bool ui_menubar_is_floating() {
	return !g_config->header_pinned && base_view3d_show;
}

i32 ui_menu_panel_x() {
	if (ui_menubar_is_floating()) {
		return base_view_x(0) + 5 * UI_SCALE();
	}
	return 0;
}

i32 ui_menu_top_y() {
#ifdef IRON_IOS
	if (config_is_iphone()) {
		return UI_ELEMENT_H() + UI_ELEMENT_OFFSET();
	}
#endif

	if (g_config->touch_ui) {
		return 0;
	}

	return UI_ELEMENT_H();
}

i32 ui_menu_panel_y() {
#ifdef IRON_IOS
	if (config_is_iphone()) {
		return ui_header_h;
	}
#endif

	if (ui_menubar_is_floating()) {
		return base_y() + 5 * UI_SCALE();
	}
	return 0;
}

void ui_menubar_render_ui_save_project_on_next_frame(void *_) {
	project_save(false);
	box_projects_show();
}

void ui_menubar_render_ui_save_project(void *_) {
	sys_notify_on_end_frame(&ui_menubar_render_ui_save_project_on_next_frame, NULL);
}

void ui_menubar_draw_category_items_about_box() {
	gpu_texture_t *img = data_get_texture("badge.k");
	ui_image(img, 0xffffffff, -1.0);
	ui_end_element();

	ui_text_area(&_ui_menu_render_msg, &ui_menubar_about_line, UI_ALIGN_LEFT, false, "", false);

	ui_row3();

#if defined(IRON_WINDOWS) || defined(IRON_LINUX) || defined(IRON_MACOS)
	if (ui_icon_button(tr("Copy"), ICON_COPY, UI_ALIGN_CENTER)) {
		iron_copy_to_clipboard(_ui_menu_render_msg);
	}
#else
	ui_end_element();
#endif

	if (ui_icon_button(tr("Contributors"), ICON_LINK, UI_ALIGN_CENTER)) {
		iron_load_url("https://github.com/armory3d/armorpaint/graphs/contributors");
	}
	if (ui_icon_button(tr("OK"), ICON_CHECK, UI_ALIGN_CENTER)) {
		ui_box_hide();
	}
}

void ui_menubar_draw_category_items_on_check_for_updates_downloaded(char *url, buffer_t *buffer) {
	if (buffer != NULL) {
		// Compare versions
		update_info_t *update         = json_parse(sys_buffer_to_string(buffer));
		i32            update_version = math_floor(update->version);
		if (update_version > 0) {
			char *date   = config_get_date(); // 2019 -> 19
			date         = string_copy(substring(date, 2, string_length(date)));
			i32 date_int = parse_int(string_replace_all(date, "-", ""));
			if (update_version > date_int) {
				any_map_t *vars = any_map_create();
				any_map_set(vars, "url", manifest_url);
				ui_box_show_message(tr("Update"), vtr("Update is available!\nPlease visit {url}.", vars), false);
				map_free(vars);
			}
			else {
				ui_box_show_message(tr("Update"), tr("You are up to date!"), false);
			}
		}
	}
	else {
		any_map_t *vars = any_map_create();
		any_map_set(vars, "url", manifest_url);
		ui_box_show_message(tr("Update"), vtr("Unable to check for updates.\nPlease visit {url}.", vars), false);
		map_free(vars);
	}
}

void ui_menubar_capture_screenshot(void *_) {
	ui_menubar_capture_screenshot_frame++;
	if (ui_menubar_capture_screenshot_frame == 2) {
		viewport_capture_screenshot();
		sys_remove_update(ui_menubar_capture_screenshot);
	}
}

void ui_menubar_import_envmap(char *path) {
	if (!path_has_ext(path, "hdr")) {
		console_error(tr("Error: .hdr file expected"));
		return;
	}
	import_asset_run(path, -1.0, -1.0, true, true, NULL);
}

viewport_mode_t ui_menubar_string_to_viewport_mode(char *s) {
	if (string_equals(s, tr("Lit")))
		return VIEWPORT_MODE_LIT;
	if (string_equals(s, tr("Base Color")))
		return VIEWPORT_MODE_BASE_COLOR;
	if (string_equals(s, tr("Normal")))
		return VIEWPORT_MODE_NORMAL_MAP;
	if (string_equals(s, tr("Occlusion")))
		return VIEWPORT_MODE_OCCLUSION;
	if (string_equals(s, tr("Roughness")))
		return VIEWPORT_MODE_ROUGHNESS;
	if (string_equals(s, tr("Metallic")))
		return VIEWPORT_MODE_METALLIC;
	if (string_equals(s, tr("Opacity")))
		return VIEWPORT_MODE_OPACITY;
	if (string_equals(s, tr("Height")))
		return VIEWPORT_MODE_HEIGHT;
	if (string_equals(s, tr("Emission")))
		return VIEWPORT_MODE_EMISSION;
	if (string_equals(s, tr("Subsurface")))
		return VIEWPORT_MODE_SUBSURFACE;
	if (string_equals(s, tr("TexCoord")))
		return VIEWPORT_MODE_TEXCOORD;
	if (string_equals(s, tr("Object Normal")))
		return VIEWPORT_MODE_OBJECT_NORMAL;
	if (string_equals(s, tr("World Normal")))
		return VIEWPORT_MODE_WORLD_NORMAL;
	if (string_equals(s, tr("Material ID")))
		return VIEWPORT_MODE_MATERIAL_ID;
	if (string_equals(s, tr("Object ID")))
		return VIEWPORT_MODE_OBJECT_ID;
	if (string_equals(s, tr("Mask")))
		return VIEWPORT_MODE_MASK;
	if (string_equals(s, tr("Path Traced")))
		return VIEWPORT_MODE_PATH_TRACE;
	return VIEWPORT_MODE_LIT;
}

char *ui_menubar_viewport_mode_to_string(viewport_mode_t m) {
	if (m == VIEWPORT_MODE_LIT)
		return "Lit";
	if (m == VIEWPORT_MODE_BASE_COLOR)
		return "Base Color";
	if (m == VIEWPORT_MODE_NORMAL_MAP)
		return "Normal";
	if (m == VIEWPORT_MODE_OCCLUSION)
		return "Occlusion";
	if (m == VIEWPORT_MODE_ROUGHNESS)
		return "Roughness";
	if (m == VIEWPORT_MODE_METALLIC)
		return "Metallic";
	if (m == VIEWPORT_MODE_OPACITY)
		return "Opacity";
	if (m == VIEWPORT_MODE_HEIGHT)
		return "Height";
	if (m == VIEWPORT_MODE_EMISSION)
		return "Emission";
	if (m == VIEWPORT_MODE_SUBSURFACE)
		return "Subsurface";
	if (m == VIEWPORT_MODE_TEXCOORD)
		return "TexCoord";
	if (m == VIEWPORT_MODE_OBJECT_NORMAL)
		return "Object Normal";
	if (m == VIEWPORT_MODE_WORLD_NORMAL)
		return "World Normal";
	if (m == VIEWPORT_MODE_MATERIAL_ID)
		return "Material ID";
	if (m == VIEWPORT_MODE_OBJECT_ID)
		return "Object ID";
	if (m == VIEWPORT_MODE_MASK)
		return "Mask";
	if (m == VIEWPORT_MODE_PATH_TRACE)
		return "Path Traced";
	return "Lit";
}

static void ui_menubar_delete_unused(void *_) {
	tab_stages_delete_unused();
	tab_materials_delete_unused();
	tab_textures_delete_unused();
}

void ui_menubar_draw_category_items() {
	if (ui_menubar_category == MENUBAR_CATEGORY_FILE) {
		if (ui_menu_button(tr("New Project..."), any_map_get(g_keymap, "file_new"), ICON_FILE_NEW)) {
			project_new_box();
		}
		if (ui_menu_button(tr("Open..."), any_map_get(g_keymap, "file_open"), ICON_FOLDER_OPEN)) {
			project_open();
		}
#ifdef IRON_WASM
		char *open_recent = tr("Cloud Projects...");
#else
		char *open_recent = tr("Open Recent...");
#endif
		if (ui_menu_button(open_recent, any_map_get(g_keymap, "file_open_recent"), ICON_REPLAY)) {
			box_projects_show();
		}
		if (ui_menu_button(tr("Save"), any_map_get(g_keymap, "file_save"), ICON_SAVE)) {
			project_save(false);
		}
		if (ui_menu_button(tr("Save As..."), any_map_get(g_keymap, "file_save_as"), ICON_SAVE_AS)) {
			project_save_as(false);
		}
#ifdef IRON_WASM
		if (ui_menu_button(tr("Save to Cloud..."), "", ICON_CLOUD)) {
			box_projects_cloud_save_show(false);
		}
#endif

		if (ui_menu_sub_button(tr("Assets"))) {
			ui_menu_sub_begin(2);
			g_ui->changed = false;
			ui_check(&g_context->pack_assets_on_save, tr("Pack Assets"), "");
			if (g_ui->changed) {
				ui_menu_keep_open = true;
			}
			if (ui_menu_button(tr("Delete Unused"), "", ICON_DELETE)) {
				sys_notify_on_next_frame(&ui_menubar_delete_unused, NULL);
			}
			ui_menu_sub_end();
		}

		ui_menu_separator();
		if (ui_menu_sub_button(tr("Import"))) {
			ui_menu_sub_begin(7);
			if (ui_menu_button(tr("Texture..."), any_map_get(g_keymap, "file_import_assets"), ICON_IMAGE)) {
				project_import_asset(string_array_join(path_texture_formats(), ","), false);
			}
			if (ui_menu_button(tr("Envmap..."), "", ICON_LANDSCAPE)) {
				ui_files_show("hdr", false, false, &ui_menubar_import_envmap);
			}
			if (ui_menu_button(tr("Font..."), "", ICON_FONT)) {
				project_import_asset("ttf,ttc,otf", true);
			}
			if (ui_menu_button(tr("Material..."), "", ICON_SPHERE)) {
				project_import_material();
			}
			if (ui_menu_button(tr("Brush..."), "", ICON_PAINT)) {
				project_import_brush();
			}
			if (ui_menu_button(tr("Swatches..."), "", ICON_PALETTE)) {
				project_import_swatches(false);
			}
			if (ui_menu_button(tr("Mesh..."), "", ICON_CUBE)) {
				project_import_mesh(true, NULL);
			}
			ui_menu_sub_end();
		}
		if (ui_menu_button(tr("Reimport Mesh"), any_map_get(g_keymap, "file_reimport_mesh"), ICON_SYNC)) {
			project_reimport_mesh();
		}
		if (ui_menu_button(tr("Reimport Textures"), any_map_get(g_keymap, "file_reimport_textures"), ICON_SYNC)) {
			project_reimport_textures();
		}
		ui_menu_separator();
		if (ui_menu_sub_button(tr("Export"))) {
			ui_menu_sub_begin(4);
			if (ui_menu_button(tr("Textures..."), any_map_get(g_keymap, "file_export_textures_as"), ICON_IMAGE)) {
				g_context->layers_export = EXPORT_MODE_VISIBLE;
				box_export_tab           = 0;
				box_export_show_textures();
			}
			if (ui_menu_button(tr("Swatches..."), "", ICON_PALETTE)) {
				project_export_swatches();
			}
			if (ui_menu_button(tr("Mesh..."), "", ICON_CUBE)) {
				g_context->export_mesh_index = 0; // All
				box_export_show_mesh();
			}
			if (ui_menu_button(tr("Player..."), "", ICON_PLAY)) {
				box_export_show_player();
			}
			ui_menu_sub_end();
		}
		if (ui_menu_button(tr("Bake Material..."), "", ICON_BAKE)) {
			box_export_show_bake_material();
		}
		ui_menu_separator();
		if (ui_menu_button(tr("Exit"), "", ICON_EXIT)) {
#if defined(IRON_WINDOWS) || defined(IRON_LINUX) || defined(IRON_MACOS)
			_save_and_quit_callback_internal();
#else
			iron_stop();
#endif
		}
	}
	else if (ui_menubar_category == MENUBAR_CATEGORY_EDIT) {
		char *step_undo = "";
		char *step_redo = "";
		if (history_undos > 0) {
			step_undo = string_copy(history_steps->buffer[history_steps->length - 1 - history_redos]->name);
		}
		if (history_redos > 0) {
			step_redo = string_copy(history_steps->buffer[history_steps->length - history_redos]->name);
		}

		g_ui->enabled        = history_undos > 0;
		any_map_t *vars_undo = any_map_create();
		any_map_set(vars_undo, "step", step_undo);
		if (ui_menu_button(vtr("Undo {step}", vars_undo), any_map_get(g_keymap, "edit_undo"), ICON_UNDO)) {
			history_undo();
			ui_menu_keep_open = true;
		}
		map_free(vars_undo);

		g_ui->enabled        = history_redos > 0;
		any_map_t *vars_redo = any_map_create();
		any_map_set(vars_redo, "step", step_redo);
		if (ui_menu_button(vtr("Redo {step}", vars_redo), any_map_get(g_keymap, "edit_redo"), ICON_REDO)) {
			history_redo();
			ui_menu_keep_open = true;
		}
		map_free(vars_redo);

		g_ui->enabled = true;
		ui_menu_separator();

		// History steps
		i32  history_max     = history_steps->length > g_config->undo_steps + 1 ? history_steps->length : g_config->undo_steps + 1; // Groups hold several steps
		i32  history_active  = history_steps->length - 1 - history_redos;
		i32  history_index   = history_active;
		bool history_changed = false;
		for (i32 i = 0; i < history_max; ++i) {
			if (i < history_steps->length) {
				ui_radio(&history_index, i, history_steps->buffer[i]->name, "");
			}
			else {
				g_ui->enabled = false;
				ui_radio(&history_index, i, tr("History"), "");
				g_ui->enabled = true;
			}
			history_changed |= ui_item_changed();
		}
		if (history_changed) {
			i32 diff = history_index - history_active;
			while (diff > 0) {
				diff--;
				history_redo();
			}
			while (diff < 0) {
				diff++;
				history_undo();
			}
			ui_menu_keep_open = true;
		}

		ui_menu_separator();
		if (ui_menu_button(tr("Preferences..."), any_map_get(g_keymap, "edit_prefs"), ICON_COG)) {
			box_preferences_show();
		}
	}
	else if (ui_menubar_category == MENUBAR_CATEGORY_VIEWPORT) {
		g_ui->changed = false;

		world_data_t *p = scene_world;
		ui_menu_align();
		ui_slider(&p->strength, tr("Environment"), 0.0, 4.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		if (ui_item_changed()) {
			g_context->ddirty = 2;
		}

		f32 envmap_angle = g_context->envmap_angle / (float)math_pi() * 180.0;
		if (envmap_angle < 0) {
			envmap_angle += (math_floor(-envmap_angle / 360.0) + 1) * 360;
		}
		else if (envmap_angle > 360) {
			envmap_angle -= math_floor(envmap_angle / 360.0) * 360;
		}
		ui_menu_align();
		ui_set_next_id((ui_id_t)&g_context->envmap_angle);
		ui_slider(&envmap_angle, tr("Environment Angle"), 0.0, 360.0, true, 1, true, UI_ALIGN_RIGHT, true);
		bool envmap_angle_changed = ui_item_changed();
		g_context->envmap_angle   = envmap_angle / 180.0 * math_pi();
		if (g_ui->is_hovered) {
			any_map_t *vars = any_map_create();
			any_map_set(vars, "shortcut", any_map_get(g_keymap, "rotate_envmap"));
			ui_tooltip(vtr("{shortcut} and move mouse", vars));
			map_free(vars);
		}
		if (envmap_angle_changed) {
			g_context->ddirty = 2;
		}

		ui_check(&g_context->split_view, string_tmp(" %s", tr("Split View")), "");
		if (ui_item_changed()) {
			if (g_context->split_view) {
				// Both views begin with the current camera
				camera_views[0]   = scene_camera->base->transform->local;
				camera_views[1]   = camera_views[0];
				camera_origins[1] = camera_origins[0];
			}
			else if (g_context->view_index_last == 1) {
				// Keep the camera of the active view
				camera_origins[0] = camera_origins[1];
			}
			base_resize();
		}

		ui_check(&g_context->draw_wireframe, string_tmp(" %s", tr("Wireframe")), "");
		if (ui_item_changed()) {
			gpu_texture_t *current = _draw_current;
			draw_end();
			ops_uv_cache_uv_map();
			draw_begin(current, false, 0);
			make_material_parse_mesh_material();
		}

		ui_check(&g_context->draw_texels, string_tmp(" %s", tr("Texels")), "");
		if (ui_item_changed()) {
			make_material_parse_mesh_material();
		}

		ui_check(&g_context->show_grid, string_tmp(" %s", tr("Grid")), "");
		if (ui_item_changed()) {
			g_context->ddirty = 2;
		}

		ui_check(&g_context->show_compass, string_tmp(" %s", tr("Compass")), "");
		if (ui_item_changed()) {
			g_context->ddirty = 2;
		}

		ui_check(&g_context->show_envmap, string_tmp(" %s", tr("Envmap")), "");
		if (ui_item_changed()) {
			context_load_envmap();
			g_context->ddirty = 2;
		}

		ui_check(&g_context->show_envmap_blur, string_tmp(" %s", tr("Blur Envmap")), "");
		if (ui_item_changed()) {
			g_context->ddirty = 2;
		}

		ui_check(&g_context->show_envmap_spheres, string_tmp(" %s", tr("Envmap Spheres")), "");
		if (ui_item_changed()) {
			g_context->ddirty = 2;
		}

		if (ui_menu_button(tr("Reset Envmap"), "", ICON_NONE)) {
			project_set_default_envmap();
			g_context->ddirty = 2;
		}

		if (ui_menu_button(tr("Capture Screenshot"), "", ICON_PHOTO)) {
			g_context->capturing_screenshot     = true;
			ui_menubar_capture_screenshot_frame = 0;
			sys_notify_on_update(&ui_menubar_capture_screenshot, NULL);
			g_ui->changed = false; // Close menu
		}

		// if (g_config->experimental) {
		// 	ui_check(&g_context->capture_background, tr("Capture Background"), "", NULL);
		// }

		if (!viewport_recording && ui_menu_button(tr("Capture Video"), "", ICON_MOVIE)) {
			viewport_capture_video_begin();
			g_ui->changed = false; // Close menu
		}
		if (viewport_recording && ui_menu_button(tr("Stop Capture"), "", ICON_STOP)) {
			viewport_capture_video_end();
			g_ui->changed = false; // Close menu
		}

		if (ui_menu_button(tr("Run in Player"), "f5", ICON_PLAY)) {
			base_run_in_player();
			g_ui->changed = false; // Close menu
		}
#ifdef IRON_WASM
		if (g_config->experimental && ui_menu_button(tr("Share Player Link"), "", ICON_LINK)) {
			base_share_player();
			g_ui->changed = false; // Close menu
		}
#endif

		context_update_envmap();

		if (g_ui->changed) {
			ui_menu_keep_open = true;
		}
	}
	else if (ui_menubar_category == MENUBAR_CATEGORY_MODE) {
		i32             mode         = g_context->viewport_mode;
		bool            mode_changed = false;
		string_array_t *modes        = base_get_viewport_modes();
		string_array_t *shortcuts    = base_get_viewport_mode_shortcuts();

		for (i32 i = 0; i < modes->length; ++i) {
			char *shortcut = g_config->touch_ui ? "" : string_tmp("%s, %s", any_map_get(g_keymap, "viewport_mode"), shortcuts->buffer[i]);
			ui_radio(&mode, i, modes->buffer[i], shortcut);
			mode_changed |= ui_item_changed();
		}

		if (mode_changed) {
			viewport_mode_t m = ui_menubar_string_to_viewport_mode(modes->buffer[mode]);
			context_set_viewport_mode(m);
			ui_menu_keep_open = true;
		}
	}
	else if (ui_menubar_category == MENUBAR_CATEGORY_CAMERA) {
		if (ui_menu_button(tr("Reset"), any_map_get(g_keymap, "view_reset"), ICON_NONE)) {
			viewport_reset();
			viewport_scale_to_bounds(2.0);
		}
		ui_menu_separator();

		bool full = true;

#ifdef IRON_IOS
		if (config_is_iphone()) {
			full = false;
		}
#endif

		if (full) {

			if (ui_menu_sub_button(tr("View"))) {
				ui_menu_sub_begin(6);
				if (ui_menu_button(tr("Front"), any_map_get(g_keymap, "view_front"), ICON_NONE)) {
					viewport_set_view(0, -1, 0, math_pi() / 2.0, 0, 0);
				}
				if (ui_menu_button(tr("Back"), any_map_get(g_keymap, "view_back"), ICON_NONE)) {
					viewport_set_view(0, 1, 0, math_pi() / 2.0, 0, math_pi());
				}
				if (ui_menu_button(tr("Right"), any_map_get(g_keymap, "view_right"), ICON_NONE)) {
					viewport_set_view(1, 0, 0, math_pi() / 2.0, 0, math_pi() / 2.0);
				}
				if (ui_menu_button(tr("Left"), any_map_get(g_keymap, "view_left"), ICON_NONE)) {
					viewport_set_view(-1, 0, 0, math_pi() / 2.0, 0, -math_pi() / 2.0);
				}
				if (ui_menu_button(tr("Top"), any_map_get(g_keymap, "view_top"), ICON_NONE)) {
					viewport_set_view(0, 0, 1, 0, 0, 0);
				}
				if (ui_menu_button(tr("Bottom"), any_map_get(g_keymap, "view_bottom"), ICON_NONE)) {
					viewport_set_view(0, 0, -1, math_pi(), 0, math_pi());
				}
				ui_menu_sub_end();
			}

			g_ui->changed = false;

			if (ui_menu_sub_button(tr("Orbit"))) {
				ui_menu_sub_begin(5);
				if (ui_menu_button(tr("Left"), any_map_get(g_keymap, "view_orbit_left"), ICON_ARROW_LEFT)) {
					viewport_orbit(-math_pi() / 12.0, 0);
				}
				if (ui_menu_button(tr("Right"), any_map_get(g_keymap, "view_orbit_right"), ICON_ARROW_RIGHT)) {
					viewport_orbit(math_pi() / 12.0, 0);
				}
				if (ui_menu_button(tr("Up"), any_map_get(g_keymap, "view_orbit_up"), ICON_ARROW_UP)) {
					viewport_orbit(0, -math_pi() / 12.0);
				}
				if (ui_menu_button(tr("Down"), any_map_get(g_keymap, "view_orbit_down"), ICON_ARROW_DOWN)) {
					viewport_orbit(0, math_pi() / 12.0);
				}
				if (ui_menu_button(tr("Opposite"), any_map_get(g_keymap, "view_orbit_opposite"), ICON_NONE)) {
					viewport_orbit_opposite();
				}
				ui_menu_sub_end();
			}
		}

		if (ui_menu_button(tr("Zoom In"), any_map_get(g_keymap, "view_zoom_in"), ICON_ZOOM_IN)) {
			viewport_zoom(0.2);
		}
		if (ui_menu_button(tr("Zoom Out"), any_map_get(g_keymap, "view_zoom_out"), ICON_ZOOM_OUT)) {
			viewport_zoom(-0.2);
		}

		ui_menu_align();
		f32 old_fov = scene_camera->data->fov;
		ui_slider(&scene_camera->data->fov, tr("FoV"), 0.3, 1.4, true, 100.0, true, UI_ALIGN_RIGHT, true);
		if (ui_item_changed()) {
			if (g_context->camera_type == CAMERA_TYPE_PERSPECTIVE && scene_camera->data->fov != old_fov) {
				transform_t *t    = scene_camera->base->transform;
				vec4_t       look = camera_object_look(scene_camera);
				f32          d    = vec4_dot(vec4_sub(camera_origins[camera_index()], t->loc), look);
				f32          d2   = d * math_tan(old_fov / 2.0) / math_tan(scene_camera->data->fov / 2.0);
				if (d > 0.0) {
					transform_move(t, look, d - d2);
				}
			}
			viewport_update_camera_type(g_context->camera_type);
		}

		if (g_context->viewport_mode == VIEWPORT_MODE_PATH_TRACE && !config_is_raytrace_fast()) {
			ui_row(f32_array_create_from_raw_tmp((f32[]){12 / 100.0, 88 / 100.0}, 2));
			ui_check(&render_path_raytrace_focus_lock, "", "");
			if (ui_item_changed()) {
				g_context->ddirty = 2;
			}
			if (!render_path_raytrace_focus_lock) {
				render_path_raytrace_focus_pick = true;
			}
			g_ui->enabled = render_path_raytrace_focus_lock;
			ui_slider(&render_path_raytrace_focus, tr("Focus Distance"), 0.0, 10.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
			g_ui->enabled = true;
			if (ui_item_changed()) {
				g_context->ddirty = 2;
			}
		}

		ui_menu_separator();
		ui_menu_align();
		ui_menu_label(tr("Pivot"), any_map_get(g_keymap, "view_pivot_center"));
		ui_menu_align();
		string_array_t *pivot_center_items = any_array_create_from_raw(
		    (void *[]){
		        tr("Cursor"),
		        tr("Center"),
		    },
		    2);
		ui_inline_radio((int *)&g_context->camera_pivot, pivot_center_items, UI_ALIGN_LEFT);

		ui_menu_separator();
		ui_menu_align();
		ui_menu_label(tr("Mode"), NULL);
		ui_menu_align();
		string_array_t *camera_controls_items = any_array_create_from_raw(
		    (void *[]){
		        tr("Orbit"),
		        tr("Rotate"),
		        tr("Fly"),
		    },
		    3);
		ui_inline_radio((int *)&g_context->camera_controls, camera_controls_items, UI_ALIGN_LEFT);

		any_map_t *vars = any_map_create();
		any_map_set(vars, "rotate_shortcut", any_map_get(g_keymap, "action_rotate"));
		any_map_set(vars, "zoom_shortcut", any_map_get(g_keymap, "action_zoom"));
		any_map_set(vars, "pan_shortcut", any_map_get(g_keymap, "action_pan"));
		char *orbit_and_rotate_tooltip = vtr("Orbit and Rotate mode:\n{rotate_shortcut} or move right mouse button to rotate.\n{zoom_shortcut} or scroll to "
		                                     "zoom.\n{pan_shortcut} or move middle mouse to pan.",
		                                     vars);
		map_free(vars);
		char *fly_tooltip = tr("Fly mode:\nHold the right mouse button and one of the following commands:\nmove mouse to rotate.\nw, up or scroll up to "
		                       "move forward.\ns, down or scroll down to move backward.\na or left to move left.\nd or right to move right.\ne to move "
		                       "up.\nq to move down.\nHold shift to move faster or alt to move slower.");
		if (g_ui->is_hovered) {
			ui_tooltip(string_tmp("%s\n\n%s", orbit_and_rotate_tooltip, fly_tooltip));
		}

		ui_menu_separator();
		ui_menu_align();
		ui_menu_label(tr("Type"), any_map_get(g_keymap, "view_camera_type"));
		ui_menu_align();
		string_array_t *camera_type_items = any_array_create_from_raw(
		    (void *[]){
		        tr("Perspective"),
		        tr("Orthographic"),
		    },
		    2);
		ui_inline_radio((int *)&g_context->camera_type, camera_type_items, UI_ALIGN_LEFT);
		if (ui_item_changed()) {
			viewport_update_camera_type(g_context->camera_type);
		}

		if (g_ui->changed) {
			ui_menu_keep_open = true;
		}
	}
	else if (ui_menubar_category == MENUBAR_CATEGORY_HELP) {
		if (ui_menu_button(tr("Manual"), "", ICON_HELP)) {
			iron_load_url("https://armorpaint.org/manual");
		}
		if (ui_menu_button(tr("How To"), "", ICON_HELP)) {
			iron_load_url("https://forums.armorpaint.org/c/how-to");
		}
		if (ui_menu_button(tr("What's New"), "", ICON_LINK)) {
			iron_load_url("https://forums.armorpaint.org/c/news");
		}
		if (ui_menu_button(tr("Issue Tracker"), "", ICON_LINK)) {
			iron_load_url("https://github.com/armory3d/armorpaint/issues");
		}
		if (ui_menu_button(tr("Report Bug"), "", ICON_LINK)) {
#if defined(IRON_MACOS) || defined(IRON_IOS) // Limited url length
			iron_load_url(string("https://github.com/armory3d/armorpaint/issues/new?labels=bug&template=bug_report.md&body=*%s%%20%s-%s,%%20%s", manifest_title,
			                     manifest_version, config_get_sha(), iron_system_id()));
#else
			iron_load_url(string("https://github.com/armory3d/armorpaint/issues/new?labels=bug&template=bug_report.md&body=*%s%%20%s-%s,%%20%s*%%0A%%0A**Issue "
			                     "description:**%%0A%%0A**Steps to reproduce:**%%0A%%0A",
			                     manifest_title, manifest_version, config_get_sha(), iron_system_id()));
#endif
		}
		if (ui_menu_button(tr("Request Feature"), "", ICON_LINK)) {
#if defined(IRON_MACOS) || defined(IRON_IOS) // Limited url length
			iron_load_url(
			    string("https://github.com/armory3d/armorpaint/issues/new?labels=feature%%20request&template=feature_request.md&body=*%s%%20%s-%s,%%20%s",
				       manifest_title, manifest_version, config_get_sha(), iron_system_id()));
#else
			iron_load_url(string("https://github.com/armory3d/armorpaint/issues/"
			                     "new?labels=feature%%20request&template=feature_request.md&body=*%s%%20%s-%s,%%20%s*%%0A%%0A**Feature description:**%%0A%%0A",
			                     manifest_title, manifest_version, config_get_sha(), iron_system_id()));
#endif
		}
		ui_menu_separator();

		if (ui_menu_button(tr("Check for Updates..."), "", ICON_NONE)) {
#ifdef IRON_ANDROID
			iron_load_url(manifest_url_android);
#elif defined(IRON_IOS)
			iron_load_url(manifest_url_ios);
#else
			// Retrieve latest version number
			iron_file_download("https://check-for-updates.armory3d.workers.dev", &ui_menubar_draw_category_items_on_check_for_updates_downloaded, 0, NULL);
#endif
		}

		if (ui_menu_button(tr("About..."), "", ICON_INFO)) {

			char *msg = string("%s.org - v%s (%s) - %s\n", manifest_title, manifest_version, config_get_date(), config_get_sha());
			msg       = string("%s%s - %s", msg, iron_system_id(), strings_graphics_api());

			char *gpu = gpu_device_name();
			msg       = string("%s\n%s", msg, gpu);

			_ui_menu_render_msg = string_copy(msg);
			ui_box_show_custom(&ui_menubar_draw_category_items_about_box, 400, 320, NULL, true, tr("About"));
		}
	}
	else if (ui_menubar_category == MENUBAR_CATEGORY_WINDOW) {
#if defined(IRON_WINDOWS) || defined(IRON_LINUX) || defined(IRON_MACOS) || defined(IRON_WASM)
		if (ui_menu_button(tr("Toggle Fullscreen"), "alt+enter", ICON_FULLSCREEN)) {
			base_toggle_fullscreen();
		}
#endif

		if (ui_menu_button(tr("Distract Free"), any_map_get(g_keymap, "view_distract_free"), ICON_NONE)) {
			ui_base_toggle_distract_free();
			g_ui->is_hovered = false;
		}

		ui_menu_separator();
		// Reset the layout to the picked workspace
		if (ui_menu_sub_button(tr("Workspace"))) {
			ui_menu_sub_begin(5);
			if (ui_menu_button(tr("3D View"), "", ICON_NONE)) {
				base_set_workspace(WORKSPACE_PRESET_VIEW_3D);
			}
			if (ui_menu_button(tr("2D View"), "", ICON_NONE)) {
				base_set_workspace(WORKSPACE_PRESET_VIEW_2D);
			}
			if (ui_menu_button(tr("Nodes"), "", ICON_NONE)) {
				base_set_workspace(WORKSPACE_PRESET_NODES);
			}
			if (ui_menu_button(tr("Scripts"), "", ICON_NONE)) {
				base_set_workspace(WORKSPACE_PRESET_SCRIPT);
			}
			if (ui_menu_button(tr("Player"), "", ICON_NONE)) {
				sys_notify_on_next_frame(player_start, NULL);
			}
			ui_menu_sub_end();
		}
		if (ui_menu_sub_button(tr("Tabs"))) {
			i32 tab_count = 0;
			for (i32 i = 0; i < TAB_COUNT; ++i) {
				if (ui_base_get_tab(i) != NULL) {
					tab_count++;
				}
			}
			ui_menu_sub_begin(tab_count);
			static bool tab_visible[TAB_COUNT];
			for (i32 i = 0; i < TAB_COUNT; ++i) {
				tab_draw_t *tab = ui_base_get_tab(i);
				if (tab == NULL) {
					continue;
				}
				tab_visible[i] = ui_dock_tab_open(i);
				ui_check(&tab_visible[i], string_tmp(" %s", tr(tab->name)), "");
				if (ui_item_changed()) {
					tab_visible[i] ? ui_base_show_tab(i) : ui_base_close_tab(i);
					ui_menu_keep_open = true;
				}
			}
			ui_menu_sub_end();
		}

		ui_menu_separator();
		ui_menubar_draw_tools();
	}
}

void ui_menubar_draw_tools() {
	ui_menu_align();
	ui_menu_label(tr("Tools"), NULL);
	bool            tools_changed = false;
	string_array_t *tools_items   = any_array_create_from_raw(
	    (void *[]){
	        tr("Paint"),
	        tr("Sculpt"),
	        tr("Object"),
	    },
	    3);

	for (i32 i = 0; i < tools_items->length; ++i) {
		ui_radio((int *)&g_config->tools, i, tools_items->buffer[i], "");
		tools_changed |= ui_item_changed();
	}

	if (tools_changed) {
		config_save();
		base_update_tools();
	}
}

void ui_menubar_show_menu(i32 category) {
	if (ui_menu_show && ui_menubar_category == category) {
		return;
	}

	ui_menu_show        = true;
	ui_menu_show_first  = true;
	ui_menu_commands    = ui_menubar_draw_category_items;
	ui_menubar_category = category;

	i32 panel_x = ui_menu_panel_x();
	i32 panel_y = ui_menu_panel_y();
	ui_menu_x   = math_floor(g_ui->_x - g_ui->_w) + panel_x;
	ui_menu_y   = math_floor(ui_MENUBAR_H(g_ui)) + panel_y;
	if (g_config->touch_ui) {
		i32 menu_w = math_floor(base_default_element_w * UI_SCALE() * 2.0);
		ui_menu_x -= math_floor((menu_w - g_ui->_w) / 2.0) + math_floor(ui_header_h / 2.0);
		ui_menu_x += math_floor(2 * UI_SCALE());
		ui_menu_y -= math_floor(2 * UI_SCALE());
		ui_menu_keep_open = true;
	}
}

static string_array_t *ui_menubar_categories() {
	return any_array_create_from_raw_tmp(
	    (void *[]){
	        tr("File"),
	        tr("Edit"),
	        tr("Viewport"),
	        tr("Mode"),
	        tr("Camera"),
	        tr("Window"),
	        tr("Help"),
	    },
	    7);
}

void ui_menubar_update_w() {
	if (g_config->touch_ui) {
		return;
	}
	string_array_t *categories = ui_menubar_categories();
	f32             x          = base_view3d_show ? 0 : 1;
	for (i32 i = 0; i < categories->length; ++i) {
		x += draw_string_width(g_ui->ops->font, g_ui->font_size, categories->buffer[i]) + 25.0 * UI_SCALE();
	}
	i32 w = math_min(math_floor(x + 10), ui_dock_menubar_max_w());
	if (ui_menubar_w < w) {
		ui_menubar_w = w;
	}
}

void ui_menubar_render_ui() {
	if (g_config->touch_ui && !base_view3d_show) {
		return;
	}

	i32 item_w  = ui_toolbar_w(false);
	i32 panel_x = ui_menu_panel_x();
	i32 panel_y = ui_menu_panel_y();

	// Menubar is drawn in a row of its own when the tab names leave no space for it
	i32 window_w = ui_dock_is_menubar_row() ? iron_window_width() : ui_menubar_w;
	if (ui_window(ui_menubar_menu_handle, panel_x, panel_y, window_w, ui_header_h, false)) {
		if (ui_dock_is_menubar_row()) {
			ui_fill(0, 0, g_ui->_window_w, g_ui->_window_h + 4, g_theme->SEPARATOR_COL);
		}

		if (!base_view3d_show) {
			g_ui->_x += 1;
		}

		ui_begin_menu();

		if (g_config->touch_ui) {
			g_ui->_w = item_w;

			if (ui_menubar_icon_button(ICON_MENU)) {
				box_preferences_show();
			}
			if (ui_menubar_icon_button(ICON_PROJECTS)) {
				// Save project icon in lit mode
				context_set_viewport_mode(VIEWPORT_MODE_LIT);
				console_toast(tr("Saving project"));
				sys_notify_on_next_frame(&ui_menubar_render_ui_save_project, NULL);
			}
			if (ui_menubar_icon_button(ICON_IMPORT)) {
				project_import_asset(NULL, true);
			}
			if (ui_menubar_icon_button(ICON_EXPORT)) {
				box_export_tab = 0;
				box_export_show_textures();
			}
			i32 size = math_floor(g_ui->_w / (float)UI_SCALE());
			if (ui_menu_show && ui_menubar_category == MENUBAR_CATEGORY_VIEWPORT) {
				ui_fill(0, -6, size, size - 4, g_theme->HIGHLIGHT_COL);
			}
			if (ui_menubar_icon_button(ICON_IMAGE)) {
				ui_menubar_show_menu(MENUBAR_CATEGORY_VIEWPORT);
			}
			if (ui_menu_show && ui_menubar_category == MENUBAR_CATEGORY_MODE) {
				ui_fill(0, -6, size, size - 4, g_theme->HIGHLIGHT_COL);
			}
			if (ui_menubar_icon_button(ICON_SUN)) {
				ui_menubar_show_menu(MENUBAR_CATEGORY_MODE);
			}
			if (ui_menu_show && ui_menubar_category == MENUBAR_CATEGORY_CAMERA) {
				ui_fill(0, -6, size, size - 4, g_theme->HIGHLIGHT_COL);
			}
			if (ui_menubar_icon_button(ICON_CAMERA)) {
				ui_menubar_show_menu(MENUBAR_CATEGORY_CAMERA);
			}
			if (ui_menu_show && ui_menubar_category == MENUBAR_CATEGORY_WINDOW) {
				ui_fill(0, -6, size, size - 4, g_theme->HIGHLIGHT_COL);
			}
			if (ui_menubar_icon_button(ICON_WORKSPACE)) {
				ui_menubar_show_menu(MENUBAR_CATEGORY_WINDOW);
			}

			bool full = true;
#ifdef IRON_IOS
			if (config_is_iphone()) {
				full = false;
			}
#endif

			// if (ui_menu_show && ui_menubar_category == MENUBAR_CATEGORY_HELP) {
			// 	ui_fill(0, -6, size, size - 4, g_theme->HIGHLIGHT_COL);
			// }
			// if (full && ui_menubar_icon_button(ICON_HELP)) {
			// 	ui_menubar_show_menu(MENUBAR_CATEGORY_HELP);
			// }

			g_ui->enabled = history_undos > 0;
			if (ui_menubar_icon_button(ICON_UNDO)) {
				history_undo();
			}
			g_ui->enabled = history_redos > 0;
			if (full && ui_menubar_icon_button(ICON_REDO)) {
				history_redo();
			}
			g_ui->enabled = true;
		}
		else {
			string_array_t *categories = ui_menubar_categories();
			for (i32 i = 0; i < categories->length; ++i) {
				if (ui_menubar_button(categories->buffer[i]) || (ui_menu_show && ui_menu_commands == ui_menubar_draw_category_items && g_ui->is_hovered)) {
					ui_menubar_show_menu(i);
				}
			}
		}

		// Store real menubar w
		if (ui_menubar_w < g_ui->_x + 10) {
			ui_menubar_w               = math_floor(g_ui->_x + 10);
			ui_toolbar_handle->redraws = 2;
		}
		// Crop menubar to the space it is drawn in
		i32 max_w = ui_dock_menubar_max_w();
		if (ui_menubar_w > max_w) {
			ui_menubar_w               = max_w;
			ui_toolbar_handle->redraws = 2;
		}

		ui_end_menu();
	}
}

bool ui_menubar_icon_button(i32 i) {
	u32            col         = g_theme->WINDOW_BG_COL;
	bool           light       = col > 0xff666666;
	i32            icon_accent = light ? 0xff666666 : 0xffaaaaaa;
	gpu_texture_t *img         = resource_get("icons.k");
	rect_t        *rect        = resource_tile50(img, i);
	return ui_sub_image(img, icon_accent, -1.0, rect->x, rect->y, rect->w, rect->h) == UI_STATE_RELEASED;
}
