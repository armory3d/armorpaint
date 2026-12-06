
#include "../global.h"

ui_color_state_t ui_header_color_state;
static f64       ui_header_progress_last = 0.0;

void ui_header_init() {
	ui_header_handle->layout       = UI_LAYOUT_HORIZONTAL;
	ui_header_split_handle->layout = UI_LAYOUT_HORIZONTAL;
}

static bool ui_header_is_horizontal() {
	return g_ui->current_window != NULL && g_ui->current_window->layout == UI_LAYOUT_HORIZONTAL;
}

static void ui_header_pressure_row() {
	if (pen_connected && !ui_header_is_horizontal()) {
		f32 button = UI_ELEMENT_H() / (f32)g_ui->_w;
		ui_row(f32_array_create_from_raw_tmp((f32[]){1.0 - button, button}, 2));
	}
}

static void ui_header_pressure_seam(i32 x, i32 y, i32 w, i32 h, u32 color, bool shadows) {
	draw_set_color(color);
	draw_filled_rect(x, y, w, h);
	if (shadows) {
		draw_set_color(color + 0x00080808);
		draw_filled_rect(x, y, w, 1);
		draw_set_color(color + 0x00030303);
		draw_filled_rect(x, y + h - 1, w, 1);
	}
}

static void ui_header_pressure_toggle(bool *value) {
	if (!pen_connected) {
		return;
	}
	i32  _w              = g_ui->_w;
	i32  _BUTTON_COL     = g_theme->BUTTON_COL;
	i32  _HOVER_COL      = g_theme->HOVER_COL;
	i32  _FILL_BUTTON_BG = g_theme->FILL_BUTTON_BG;
	bool horizontal      = ui_header_is_horizontal();
	if (horizontal) {
		g_ui->_x -= UI_ELEMENT_OFFSET();
		g_ui->_w = UI_ELEMENT_H();
	}
	g_theme->FILL_BUTTON_BG = true;
	g_theme->BUTTON_COL     = *value ? g_theme->HIGHLIGHT_COL : g_theme->PRESSED_COL;
	if (*value) {
		g_theme->HOVER_COL = g_theme->HIGHLIGHT_COL;
	}

	i32  offset = g_ui->button_offset_y;
	i32  corner = g_ui->filled_round_corner_image.width;
	i32  seam_x = g_ui->_x;
	i32  seam_y = g_ui->_y + g_ui->button_offset_y;
	bool hover  = ui_get_hover(UI_ELEMENT_H());
	u32  seam   = hover && g_ui->input_down ? g_theme->PRESSED_COL : hover ? g_theme->HOVER_COL : g_theme->BUTTON_COL;

	if (ui_icon_button("", ICON_EDIT, UI_ALIGN_CENTER)) {
		*value                    = !*value;
		g_ui->changed             = true;
		ui_header_handle->redraws = 2;
		config_save();
	}
	if (g_ui->is_hovered) {
		ui_tooltip(tr("Pressure controls"));
	}

	ui_header_pressure_seam(seam_x - offset - corner, seam_y, offset + corner, UI_BUTTON_H(), g_theme->PRESSED_COL, true);
	ui_header_pressure_seam(seam_x, seam_y, offset + corner, UI_BUTTON_H(), seam, g_theme->SHADOWS);
	draw_set_color(0xffffffff);

	g_theme->BUTTON_COL     = _BUTTON_COL;
	g_theme->HOVER_COL      = _HOVER_COL;
	g_theme->FILL_BUTTON_BG = _FILL_BUTTON_BG;
	if (horizontal) {
		g_ui->_w = _w;
	}
}

// Symmetry flip toggle: a check box labelled with a two-way arrow icon
static char *ui_header_sym_flip_tooltip() {
	return tr("Flip mirrored decals, text and brush masks so they stay readable");
}

static void ui_header_sym_flip_check() {
	f32 sc     = UI_SCALE();
	i32 _w     = g_ui->_w;
	i32 icon_h = 25 * sc;
	i32 x      = g_ui->_x;
	i32 y      = g_ui->_y;
	g_ui->_w   = math_floor(g_ui->title_offset_x + icon_h + 2 * sc);
	ui_check(&g_context->sym_flip, "", "");
	bool hovered = g_ui->is_hovered;
	i32  x_next  = g_ui->_x;
	i32  y_next  = g_ui->_y;

	gpu_texture_t *icons     = resource_get("icons05x.k");
	rect_t        *rect      = resource_tile50(icons, ICON_SCULPT_STRETCH); // Two-way arrow
	g_ui->_x                 = x + g_ui->title_offset_x - 4 * sc;
	g_ui->_y                 = y + (g_config->touch_ui ? 2 * sc : 0);
	g_ui->_w                 = icon_h;
	g_ui->image_scroll_align = false;
	ui_sub_image(icons, ui_menu_color_sub(g_theme->LABEL_COL, 0x00333333), icon_h, rect->x / 2.0, rect->y / 2.0, rect->w / 2.0, rect->h / 2.0);
	g_ui->image_scroll_align = true;

	g_ui->_x = x_next;
	g_ui->_y = y_next;
	g_ui->_w = _w;
	if (hovered) {
		ui_tooltip(ui_header_sym_flip_tooltip());
	}
}

void ui_header_render_ui() {
	if (g_config->touch_ui) {
		ui_header_h = ui_header_default_h + 4;
	}
	else {
		ui_header_h = ui_header_default_h;
	}
	ui_header_h = math_floor(ui_header_h * UI_SCALE());

	if (!g_config->header_pinned) {
		return;
	}

	if (!base_view3d_show) {
		return;
	}

	static bool pen_detected = false;
	if (g_ui->is_typing || pen_detected != pen_connected) {
		ui_header_handle->redraws = 2;
	}
	pen_detected = pen_connected;

	// One header per 3D view
	i32 views = base_is_split() ? 2 : 1;
	ui_window_sync_redraws(ui_header_handle, ui_header_split_handle, views == 2);
	for (i32 i = 0; i < views; ++i) {
		if (ui_window(i == 0 ? ui_header_handle : ui_header_split_handle, base_view_x(i), base_y() - ui_header_h, base_view_w(), ui_header_h, false)) {
			g_ui->_y += 2;
			ui_header_draw_tool_properties();
		}
	}
}

void ui_header_particle_menu_draw() {
	ui_slider(&g_context->particle_lifetime, tr("Lifetime"), 0.0, 10.0, true, 1.0, true, UI_ALIGN_RIGHT, true);
	ui_slider(&g_context->particle_spawn_distance, tr("Distance"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	ui_slider(&g_context->particle_mass, tr("Mass"), 0.0, 3.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	ui_slider(&g_context->particle_random, tr("Random"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);

	ui_slider(&g_context->particle_friction, tr("Friction"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	if (ui_item_changed()) {
		physics_set_friction(g_context->particle_friction);
	}

	ui_slider(&g_context->particle_bounciness, tr("Bounce"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	if (ui_item_changed()) {
		physics_set_bounciness(g_context->particle_bounciness);
	}

	ui_slider(&g_context->particle_gravity_x, tr("Gravity X"), -10.0, 10.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	if (ui_item_changed()) {
		physics_set_gravity(g_context->particle_gravity_x, g_context->particle_gravity_y, g_context->particle_gravity_z);
	}

	ui_slider(&g_context->particle_gravity_y, tr("Gravity Y"), -10.0, 10.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	if (ui_item_changed()) {
		physics_set_gravity(g_context->particle_gravity_x, g_context->particle_gravity_y, g_context->particle_gravity_z);
	}

	ui_slider(&g_context->particle_gravity_z, tr("Gravity Z"), -10.0, 10.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	if (ui_item_changed()) {
		physics_set_gravity(g_context->particle_gravity_x, g_context->particle_gravity_y, g_context->particle_gravity_z);
	}

	if (g_ui->changed || g_ui->is_typing) {
		ui_menu_keep_open = true;
	}
}

void ui_header_draw_tool_properties_layer_preview_dirty(void *_) {
	g_context->layer_preview_dirty = true;
}

void ui_header_draw_tool_properties_color_picker_normal() {
	ui_fill(0, 0, g_ui->_w / (float)UI_SCALE(), g_theme->ELEMENT_H * 9, g_theme->SEPARATOR_COL);
	g_ui->changed = false;
	ui_color_wheel((u32 *)&g_context->picked_color->normal, &ui_header_color_state, false, -1, 10 * g_theme->ELEMENT_H * UI_SCALE(), false, NULL, NULL);
	if (g_ui->changed) {
		ui_header_handle->redraws = 2;
		ui_menu_keep_open         = true;
	}
}

void ui_header_draw_tool_properties_color_picker_base() {
	g_ui->changed = false;
	ui_color_wheel((u32 *)&g_context->picked_color->base, &ui_header_color_state, false, -1, 11 * g_theme->ELEMENT_H * UI_SCALE(), true, NULL, NULL);
	g_context->picked_color->base = color_set_ab(g_context->picked_color->base, 255);

	ui_slider(&g_context->picked_color->opacity, tr("Opacity"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	g_context->picked_color->opacity = math_max(0.0, math_min(1.0, g_context->picked_color->opacity));

	if (g_config->tools != TOOLS_SCULPT) {
		ui_row2();
		ui_text(tr("Normal"), UI_ALIGN_LEFT, 0x00000000);
		ui_state_t state = ui_swatch(g_context->picked_color->normal);
		if (state == UI_STATE_RELEASED && g_ui->combo_selected_id == 0) {
			ui_menu_draw(&ui_header_draw_tool_properties_color_picker_normal, -1, -1);
		}

		ui_slider(&g_context->picked_color->occlusion, tr("Occlusion"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		ui_slider(&g_context->picked_color->roughness, tr("Roughness"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		ui_slider(&g_context->picked_color->metallic, tr("Metallic"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		ui_slider(&g_context->picked_color->height, tr("Height"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	}

	if (g_ui->changed || g_ui->is_typing) {
		ui_header_handle->redraws = 2;
		ui_menu_keep_open         = true;
	}
}

void ui_header_draw_tool_properties_colorid_write(void *_) {
	render_target_t *rt = any_map_get(render_path_render_targets, "texpaint_colorid");
	draw_begin(rt->_image, true, g_context->colorid_picked_color);
	draw_end();
}

void ui_header_draw_tool_properties_color_picker_colorid() {
	ui_fill(0, 0, g_ui->_w / (float)UI_SCALE(), g_theme->ELEMENT_H * 9, g_theme->SEPARATOR_COL);
	g_ui->changed = false;
	ui_color_wheel(&g_context->colorid_picked_color, &ui_header_color_state, false, -1, 10 * g_theme->ELEMENT_H * UI_SCALE(), false, NULL, NULL);
	if (g_ui->changed) {
		g_context->colorid_picked_color = color_set_ab(g_context->colorid_picked_color, 255);
		sys_notify_on_next_frame(&ui_header_draw_tool_properties_colorid_write, NULL);
		g_context->ddirty          = 2;
		ui_header_handle->redraws  = 2;
		ui_toolbar_handle->redraws = 1;
		ui_menu_keep_open          = true;
	}
}

void ui_header_draw_tool_properties_to_mask(slot_layer_t *m) {
	_gpu_begin(m->texpaint, NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	gpu_set_pipeline(pipes_colorid_to_mask);
	render_target_t *rt = any_map_get(render_path_render_targets, "texpaint_colorid");
	gpu_set_texture(pipes_texpaint_colorid, rt->_image);
	gpu_set_texture(pipes_tex_colorid, project_get_image(g_project->_->assets->buffer[g_context->colorid]));
	gpu_set_vertex_buffer(const_data_screen_aligned_vb);
	gpu_set_index_buffer(const_data_screen_aligned_ib);
	gpu_draw();
	gpu_end();
	g_context->colorid_picked      = false;
	ui_toolbar_handle->redraws     = 1;
	ui_header_handle->redraws      = 1;
	g_context->layer_preview_dirty = true;
	layers_update_fill_layers();
}

void ui_header_draw_tool_properties_import(char *path) {
	import_asset_run(path, -1.0, -1.0, true, false, NULL);
	g_context->colorid = g_project->_->assets->length - 1;
	for (i32 i = 0; i < g_project->_->assets->length; ++i) {
		asset_t *a = g_project->_->assets->buffer[i];
		// Already imported
		if (string_equals(a->file, path)) {
			g_context->colorid = array_index_of(g_project->_->assets, a);
		}
	}
	g_context->ddirty          = 2;
	g_context->colorid_picked  = false;
	ui_toolbar_handle->redraws = 1;
	ui_dock_redraw(2);
}

static void ui_header_crop_layers() {
	i32 res_x = config_get_texture_res_x();
	i32 res_y = config_get_texture_res_y();
	i32 x1    = math_round(g_context->select_x1 * res_x);
	i32 y1    = math_round(g_context->select_y1 * res_y);
	i32 x2    = math_round(g_context->select_x2 * res_x);
	i32 y2    = math_round(g_context->select_y2 * res_y);
	if (x2 - x1 < 1 || y2 - y1 < 1) {
		return;
	}
	layers_crop              = true;
	layers_crop_x            = x1;
	layers_crop_y            = y1;
	base_res                 = TEXTURE_RES_CUSTOM;
	base_res_x               = x2 - x1;
	base_res_y               = y2 - y1;
	g_context->select_active = false;
	layers_on_resized();
	ui_view2d_hwnd->redraws = 2;
}

void ui_header_draw_tool_properties() {
	if (g_context->tool == TOOL_TYPE_COLORID) {
		if (g_context->colorid_picked) {
			ui_swatch(g_context->colorid_picked_color);
			if (g_ui->is_hovered && g_ui->input_released && g_ui->combo_selected_id == 0) {
				ui_menu_draw(&ui_header_draw_tool_properties_color_picker_colorid, -1, -1);
			}
		}
		g_ui->enabled = g_context->colorid_picked;
		if (ui_icon_button(tr("Clear"), ICON_ERASE, UI_ALIGN_CENTER)) {
			g_context->colorid_picked        = false;
			g_context->colorid_viewport_mask = false;
			ui_toolbar_handle->redraws       = 1;
		}
		g_ui->enabled = true;
		if (g_project->_->assets->length > 0) {
			ui_combo(&g_context->colorid, base_combo_enum_texts("TEX_IMAGE"), tr("Color ID"), false, UI_ALIGN_LEFT, true);
			bool colorid_changed = ui_item_changed();
			if (ui_widget_id(&g_context->colorid, UI_ID_COMBO) == g_ui->combo_selected_id) {
				g_ui->combo_selected_images = base_combo_enum_textures("TEX_IMAGE");
			}
			if (colorid_changed) {
				g_context->ddirty          = 2;
				g_context->colorid_picked  = false;
				ui_toolbar_handle->redraws = 1;
			}
			ui_image(project_get_image(g_project->_->assets->buffer[g_context->colorid]), 0xffffffff, -1.0);
			if (g_ui->is_hovered) {
				ui_tooltip_image(project_get_image(g_project->_->assets->buffer[g_context->colorid]), 256);
			}
		}
		if (ui_icon_button(tr("Import"), ICON_FOLDER_OPEN, UI_ALIGN_CENTER)) {
			ui_files_show(string_array_join(path_texture_formats(), ","), false, true, &ui_header_draw_tool_properties_import);
		}
		g_ui->enabled = g_context->colorid_picked;
		if (ui_icon_button(tr("To Mask"), ICON_MASK, UI_ALIGN_CENTER)) {
			if (slot_layer_is_mask(g_context->layer)) {
				context_set_layer(g_context->layer->parent);
			}
			slot_layer_t *m = layers_new_mask(false, g_context->layer, -1);
			sys_notify_on_next_frame(&ui_header_draw_tool_properties_to_mask, m);
			history_new_white_mask();
		}
		g_ui->enabled = true;

		ui_check(&g_context->colorid_viewport_mask, tr("Viewport Mask"), "");
		if (ui_item_changed()) {
			make_material_parse_mesh_material();
		}
	}
	else if (g_context->tool == TOOL_TYPE_PICKER || g_context->tool == TOOL_TYPE_MATERIAL) {

		ui_state_t state = ui_swatch(color_set_ab(g_context->picked_color->base, 255));
		if (state == UI_STATE_STARTED) {
			base_drag_off_x  = -(mouse_x - g_ui->_x - g_ui->_window_x - 3);
			base_drag_off_y  = -(mouse_y - g_ui->_y - g_ui->_window_y + 1);
			base_drag_swatch = project_clone_swatch(g_context->picked_color);
		}
		if (g_ui->is_hovered) {
			ui_tooltip(tr("Drag and drop picked color to swatches, materials, layers or to the node editor"));
		}
		if (g_ui->is_hovered && g_ui->input_released && g_ui->combo_selected_id == 0) {
			ui_menu_draw(&ui_header_draw_tool_properties_color_picker_base, -1, -1);
		}
		if (ui_icon_button(tr("Add Swatch"), ICON_PLUS, UI_ALIGN_CENTER)) {
			swatch_color_t *new_swatch = project_clone_swatch(g_context->picked_color);
			new_swatch->base           = color_set_ab(new_swatch->base, 255);
			g_context->swatch          = new_swatch;
			any_array_push(g_project->swatches, new_swatch);
			history_new_swatch();
			ui_dock_redraw(2);
		}
		if (g_ui->is_hovered) {
			ui_tooltip(tr("Add picked color to swatches"));
		}

		ui_check(&g_context->picker_select_material, tr("Select Material"), "");

		ui_check(&g_context->picker_material_mask, tr("Material Mask"), "");
		if (ui_item_changed()) {
			make_material_parse_paint_material(false);
		}

		ui_check(&g_context->picker_color_mask, tr("Color Mask"), "");
		if (ui_item_changed()) {
			make_material_parse_paint_material(false);
		}

		g_ui->enabled = g_context->picker_color_mask;
		ui_slider(&g_context->picker_color_mask_tolerance, tr("Tolerance"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		g_ui->enabled = true;

		i32 _w = g_ui->_w;
		g_ui->_w *= 1.4;
		ui_check(&g_context->picker_hide_other_materials, tr("Hide Other Materials"), "");
		g_ui->_w = _w;
		if (ui_item_changed()) {
			make_material_parse_mesh_material();
		}

		if (ui_icon_button(tr("Clear"), ICON_ERASE, UI_ALIGN_CENTER)) {
			g_context->picker_hide_other_materials = false;
			g_context->picker_material_mask        = false;
			g_context->picker_color_mask           = false;
			make_material_parse_mesh_material();
			make_material_parse_paint_material(false);
		}
	}
	else if (g_context->tool == TOOL_TYPE_BRUSH || g_context->tool == TOOL_TYPE_ERASER || g_context->tool == TOOL_TYPE_FILL ||
	         g_context->tool == TOOL_TYPE_DECAL || g_context->tool == TOOL_TYPE_TEXT || g_context->tool == TOOL_TYPE_CLONE ||
	         g_context->tool == TOOL_TYPE_BLUR || g_context->tool == TOOL_TYPE_PARTICLE) {
		bool decal_mask = context_is_decal_mask();
		if (g_context->tool != TOOL_TYPE_FILL) {
			if (decal_mask) {
				ui_slider(&g_context->brush_decal_mask_radius, tr("Radius"), 0.01, 2.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
				if (g_ui->is_hovered) {
					any_map_t *vars = any_map_create();
					any_map_set(vars, "brush_radius", any_map_get(g_keymap, "brush_radius"));
					any_map_set(vars, "brush_radius_decrease", any_map_get(g_keymap, "brush_radius_decrease"));
					any_map_set(vars, "brush_radius_increase", any_map_get(g_keymap, "brush_radius_increase"));
					ui_tooltip(
					    vtr("Hold {brush_radius} and move mouse to the left or press {brush_radius_decrease} to decrease the radius\nHold {brush_radius} "
						    "and move mouse to the right or press {brush_radius_increase} to increase the radius",
						    vars));
					map_free(vars);
				}
			}
			else {
				if (!context_is_decal()) {
					ui_header_pressure_row();
				}
				ui_slider(&g_context->brush_radius, tr("Radius"), 0.01, 2.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
				if (g_ui->is_hovered) {
					any_map_t *vars = any_map_create();
					any_map_set(vars, "brush_radius", any_map_get(g_keymap, "brush_radius"));
					any_map_set(vars, "brush_radius_decrease", any_map_get(g_keymap, "brush_radius_decrease"));
					any_map_set(vars, "brush_radius_increase", any_map_get(g_keymap, "brush_radius_increase"));
					ui_tooltip(
					    vtr("Hold {brush_radius} and move mouse to the left or press {brush_radius_decrease} to decrease the radius\nHold {brush_radius} "
						    "and move mouse to the right or press {brush_radius_increase} to increase the radius",
						    vars));
					map_free(vars);
				}
				if (!context_is_decal()) {
					ui_header_pressure_toggle(&g_config->pressure_radius);
				}
			}
		}

		if (g_context->tool == TOOL_TYPE_DECAL || g_context->tool == TOOL_TYPE_TEXT) {
			ui_slider(&g_context->brush_scale_x, tr("Scale X"), 0.01, 2.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		}

		if (g_context->tool == TOOL_TYPE_BRUSH || g_context->tool == TOOL_TYPE_FILL || g_context->tool == TOOL_TYPE_DECAL ||
		    g_context->tool == TOOL_TYPE_TEXT) {
			ui_slider(&g_context->brush_scale, tr("UV Scale"), 0.01, 5.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
			if (ui_item_changed()) {
				if (g_context->tool == TOOL_TYPE_DECAL || g_context->tool == TOOL_TYPE_TEXT) {
					gpu_texture_t *current = _draw_current;
					draw_end();
					util_render_make_decal_preview();
					draw_begin(current, false, 0);
				}
			}

			ui_header_pressure_row();
			ui_slider(&g_context->brush_angle, tr("Angle"), 0.0, 360.0, true, 1, true, UI_ALIGN_RIGHT, true);
			bool angle_changed = ui_item_changed();
			if (g_ui->is_hovered) {
				any_map_t *vars = any_map_create();
				any_map_set(vars, "brush_angle", any_map_get(g_keymap, "brush_angle"));
				ui_tooltip(vtr(
				    "Hold {brush_angle} and move mouse to the left to decrease the angle\nHold {brush_angle} and move mouse to the right to increase the angle",
				    vars));
				map_free(vars);
			}
			ui_header_pressure_toggle(&g_config->pressure_angle);

			if (angle_changed) {
				make_material_parse_paint_material(true);
			}
		}

		ui_header_pressure_row();
		ui_slider(&g_context->brush_opacity, tr("Opacity"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		g_context->brush_opacity = math_max(0.0, math_min(1.0, g_context->brush_opacity));
		if (g_ui->is_hovered) {
			any_map_t *vars = any_map_create();
			any_map_set(vars, "brush_opacity", any_map_get(g_keymap, "brush_opacity"));
			ui_tooltip(vtr("Hold {brush_opacity} and move mouse to the left to decrease the opacity\nHold {brush_opacity} and move mouse to the right to "
			               "increase the opacity",
			               vars));
			map_free(vars);
		}
		ui_header_pressure_toggle(&g_config->pressure_opacity);

		if (g_context->tool == TOOL_TYPE_BRUSH || g_context->tool == TOOL_TYPE_ERASER || g_context->tool == TOOL_TYPE_CLONE || decal_mask ||
		    g_context->tool == TOOL_TYPE_PARTICLE) {
			ui_header_pressure_row();
			ui_slider(&g_context->brush_hardness, tr("Hardness"), 0.0, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
			ui_header_pressure_toggle(&g_config->pressure_hardness);
		}

		if (g_context->tool != TOOL_TYPE_ERASER && g_config->tools != TOOLS_SCULPT) {
			string_array_t *brush_blending_combo = any_array_create_from_raw_tmp(
			    (void *[]){
			        tr("Mix"),
			        tr("Darken"),
			        tr("Multiply"),
			        tr("Burn"),
			        tr("Lighten"),
			        tr("Screen"),
			        tr("Dodge"),
			        tr("Add"),
			        tr("Overlay"),
			        tr("Soft Light"),
			        tr("Linear Light"),
			        tr("Difference"),
			        tr("Subtract"),
			        tr("Divide"),
			        tr("Hue"),
			        tr("Saturation"),
			        tr("Color"),
			        tr("Value"),
			    },
			    18);
			ui_combo((int *)&g_context->brush_blending, brush_blending_combo, tr("Blending"), false, UI_ALIGN_LEFT, true);
			if (ui_item_changed()) {
				make_material_parse_paint_material(true);
			}
		}

		if ((g_context->tool == TOOL_TYPE_BRUSH || g_context->tool == TOOL_TYPE_FILL) && g_config->tools != TOOLS_SCULPT) {
			string_array_t *texcoord_combo = any_array_create_from_raw_tmp(
			    (void *[]){
			        tr("UV Map"),
			        tr("Triplanar"),
			        tr("Project"),
			    },
			    3);
			ui_combo((int *)&g_context->brush_paint, texcoord_combo, tr("TexCoord"), false, UI_ALIGN_LEFT, true);
			if (ui_item_changed()) {
				make_material_parse_paint_material(true);
			}
		}

		if (g_context->tool == TOOL_TYPE_TEXT) {
			if (g_context->text_tool_text == NULL) {
				g_context->text_tool_text = "";
			}
			ui_id_t text_id = ui_widget_id(&g_context->text_tool_text, UI_ID_TEXT);
			i32     w       = g_ui->_w;
			if (g_ui->text_selected_id == text_id || g_ui->submit_text_id == text_id) {
				g_ui->_w *= 3;
			}
			ui_text_input(&g_context->text_tool_text, "", UI_ALIGN_LEFT, true, true);
			g_ui->_w = w;
			if (ui_item_changed()) {
				gpu_texture_t *current = _draw_current;
				draw_end();
				util_render_make_text_preview();
				util_render_make_decal_preview();
				draw_begin(current, false, 0);
			}
		}

		if (g_context->tool == TOOL_TYPE_PARTICLE) {
			if (ui_button(tr("Particle"), UI_ALIGN_CENTER, "")) {
				ui_menu_draw(&ui_header_particle_menu_draw, -1, -1);
			}
		}

		if (g_context->tool == TOOL_TYPE_CLONE) {
			string_array_t *clone_layers_combo = any_array_create_from_raw_tmp(
			    (void *[]){
			        tr("Selected"),
			        tr("Visible"),
			    },
			    2);
			ui_combo(&g_context->clone_layers, clone_layers_combo, tr("Layers"), false, UI_ALIGN_LEFT, true);
			if (ui_item_changed()) {
				make_material_parse_paint_material(true);
			}
			if (ui_button(g_context->clone_set_source ? tr("Setting Source") : tr("Set Source"), UI_ALIGN_CENTER, "")) {
				g_context->clone_set_source = !g_context->clone_set_source;
			}
		}

		if (g_context->tool == TOOL_TYPE_BLUR && g_config->tools != TOOLS_SCULPT) {
			string_array_t *blur_type_combo = any_array_create_from_raw_tmp(
			    (void *[]){
			        tr("Blur"),
			        tr("Smudge"),
			    },
			    2);
			ui_combo(&g_context->blur_type, blur_type_combo, tr("Blur Type"), false, UI_ALIGN_LEFT, true);
			if (ui_item_changed()) {
				make_material_parse_paint_material(true);
			}
		}

		if (g_context->tool == TOOL_TYPE_FILL) {
			string_array_t *fill_mode_combo = any_array_create_from_raw_tmp(
			    (void *[]){
			        tr("Object"),
			        tr("Face"),
			        tr("Angle"),
			        tr("UV Island"),
			        tr("Mesh"),
			        tr("Submesh"),
			    },
			    6);
			ui_combo(&g_context->fill_type, fill_mode_combo, tr("Fill Mode"), false, UI_ALIGN_LEFT, true);
			if (ui_item_changed()) {
				if (g_context->fill_type == FILL_TYPE_FACE) {
					gpu_texture_t *current = _draw_current;
					draw_end();
					// cache_uv_map();
					util_uv_cache_triangle_map();
					draw_begin(current, false, 0);
					// draw_wireframe = true;
				}
				make_material_parse_paint_material(true);
				make_material_parse_mesh_material();
			}
		}
		else {
			i32  _w           = g_ui->_w;
			f32  sc           = UI_SCALE();
			bool touch_header = (g_config->touch_ui && g_config->header_pinned);
			if (touch_header) {
				g_ui->_x -= 4 * sc;
			}
			g_ui->_w = math_floor((touch_header ? 54 : 60) * sc);

			ui_check(&g_context->xray, tr("X-Ray"), "");
			if (ui_item_changed()) {
				make_material_parse_paint_material(true);
			}

			bool sym_changed = false;

			if (g_config->header_pinned) {
				if (g_config->touch_ui) {
					g_ui->_w = math_floor(19 * sc);
					ui_check(&g_context->sym_x, "", "");
					sym_changed |= ui_item_changed();
					g_ui->_x -= 4 * sc;
					ui_check(&g_context->sym_y, "", "");
					sym_changed |= ui_item_changed();
					g_ui->_x -= 4 * sc;
					ui_check(&g_context->sym_z, "", "");
					sym_changed |= ui_item_changed();
					g_ui->_x -= 4 * sc;
					g_ui->_w = math_floor(40 * sc);
					char *x  = tr("X");
					char *y  = tr("Y");
					char *z  = tr("Z");
					ui_text(string_tmp("%s%s%s", x, y, z), UI_ALIGN_LEFT, 0x00000000);
					ui_header_sym_flip_check();
				}
				else {
					g_ui->_w = math_floor(60 * sc);
					ui_text(tr("Symmetry"), UI_ALIGN_LEFT, 0x00000000);
					g_ui->_w = math_floor(25 * sc);
					ui_check(&g_context->sym_x, tr("X"), "");
					sym_changed |= ui_item_changed();
					ui_check(&g_context->sym_y, tr("Y"), "");
					sym_changed |= ui_item_changed();
					ui_check(&g_context->sym_z, tr("Z"), "");
					sym_changed |= ui_item_changed();
					ui_header_sym_flip_check();
				}
				g_ui->_w = _w;
			}
			else {
				// Popup
				g_ui->_w = _w;
				ui_check(&g_context->sym_x, string_tmp("%s %s", tr("Symmetry"), tr("X")), "");
				sym_changed |= ui_item_changed();
				ui_check(&g_context->sym_y, string_tmp("%s %s", tr("Symmetry"), tr("Y")), "");
				sym_changed |= ui_item_changed();
				ui_check(&g_context->sym_z, string_tmp("%s %s", tr("Symmetry"), tr("Z")), "");
				sym_changed |= ui_item_changed();
				ui_check(&g_context->sym_flip, string_tmp("%s %s", tr("Symmetry"), tr("Flip")), "");
				if (g_ui->is_hovered) {
					ui_tooltip(ui_header_sym_flip_tooltip());
				}
			}

			if (sym_changed) {
				make_material_parse_paint_material(true);
			}
		}
	}
	else if (g_context->tool >= TOOL_TYPE_PLUGIN) {
		plugin_tool_t *t = plugin_tool_get(g_context->tool);
		plugin_tool_call(t, t->on_header);
	}
	else if (g_context->tool == TOOL_TYPE_SELECT) {
		string_array_t *select_mode_combo = any_array_create_from_raw_tmp(
		    (void *[]){
		        tr("Rectangle"),
		        tr("Ellipse"),
		        tr("Polygon"),
		    },
		    3);
		i32 select_mode = g_context->select_mode;
		ui_combo(&select_mode, select_mode_combo, tr("Mode"), false, UI_ALIGN_LEFT, true);
		if (ui_item_changed()) {
			util_select_set_mode(select_mode);
		}
		g_ui->enabled = g_context->select_active;
		if (ui_icon_button(tr("Clear"), ICON_ERASE, UI_ALIGN_CENTER)) {
			g_context->select_active = false;
			make_material_parse_paint_material(false);
			ui_view2d_hwnd->redraws = 2;
		}
		g_ui->enabled = g_context->select_active && g_context->select_2d;
		if (ui_icon_button(tr("Crop"), ICON_CROP, UI_ALIGN_CENTER)) {
			ui_header_crop_layers();
		}
		g_ui->enabled = true;
	}

	if (util_shape_tool_has_segments(g_context->tool)) {
		f32 *segments = &util_shape_tool_segments[g_context->tool - TOOL_TYPE_EMPTY];
		ui_slider(segments, tr("Segments"), g_context->tool == TOOL_TYPE_PLANE ? 1.0 : 3.0, 256.0, true, 1.0, true, UI_ALIGN_RIGHT, true);
	}

	if (g_context->tool == TOOL_TYPE_TEXT_MESH) {
		if (g_context->text_tool_text == NULL) {
			g_context->text_tool_text = "";
		}
		ui_id_t text_id = ui_widget_id(&g_context->text_tool_text, UI_ID_TEXT);
		i32     w       = g_ui->_w;
		if (g_ui->text_selected_id == text_id || g_ui->submit_text_id == text_id) {
			g_ui->_w *= 3;
		}
		ui_text_input(&g_context->text_tool_text, "", UI_ALIGN_LEFT, true, true);
		g_ui->_w = w;
		ui_slider(&util_text_tool_size, tr("Size"), 0.05, 2.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
		ui_slider(&util_text_tool_depth, tr("Depth"), 0.01, 1.0, true, 100.0, true, UI_ALIGN_RIGHT, true);
	}

	if (g_context->tool == TOOL_TYPE_PATH || g_context->tool == TOOL_TYPE_CURVE) {
		ui_slider(&util_path_tool_radius, tr("Radius"), 0.01, 0.5, true, 100.0, true, UI_ALIGN_RIGHT, true);
	}

	if (g_context->tool == TOOL_TYPE_CURSOR) {
		mesh_object_t *o = g_context->paint_object != NULL ? g_context->paint_object : context_main_object();
		if (o != NULL && o->base != NULL && o->base->transform != NULL) {
			i32 _w = g_ui->_w;
			f32 sc = UI_SCALE();

			g_ui->_w = math_floor(34 * sc);
			ui_text("Loc", UI_ALIGN_LEFT, 0x00000000);
			g_ui->_w = math_floor(48 * sc);
			tab_meshes_draw_transform_loc(o, "header");

			g_ui->_w = math_floor(34 * sc);
			ui_text("Rot", UI_ALIGN_LEFT, 0x00000000);
			g_ui->_w = math_floor(48 * sc);
			tab_meshes_draw_transform_rot(o, "header");

			g_ui->_w = math_floor(40 * sc);
			ui_text("Scale", UI_ALIGN_LEFT, 0x00000000);
			g_ui->_w = math_floor(48 * sc);
			tab_meshes_draw_transform_scale(o, "header");

			g_ui->_w = _w;
		}
	}
}

void ui_header_draw_progress(f32 progress) {
	if (gpu_in_use) {
		return;
	}
	f64 t = iron_time();
	if (progress > 0.0 && progress < 1.0 && t - ui_header_progress_last < 1.0 / 30.0) {
		return;
	}
	ui_header_progress_last = t;
	i32  w                  = iron_window_width();
	i32  h                  = iron_window_height();
	i32  bw                 = w / 4;
	i32  bh                 = h / 180 > 2 ? h / 180 : 2;
	i32  bx                 = (w - bw) / 2;
	i32  by                 = (ui_header_h - bh) / 2;
	bool first_frame        = g_context->frame == 0;
	draw_begin(NULL, args_player || first_frame, 0xff202020);
	draw_set_color(g_theme->BUTTON_COL);
	draw_filled_rect(bx, by, bw, bh);
	draw_set_color(g_theme->HIGHLIGHT_COL);
	draw_filled_rect(bx, by, bw * progress, bh);
	draw_end();
	gpu_present();
}
