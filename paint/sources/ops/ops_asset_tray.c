
#include "../global.h"

any_array_t *meta_category_items(meta_category_t category) {
	switch (category) {
	case META_CATEGORY_TEXTURE:
		return g_project->_->assets;
	case META_CATEGORY_MATERIAL:
		return g_project->_->materials;
	case META_CATEGORY_BRUSH:
		return g_project->_->brushes;
	case META_CATEGORY_FONT:
		return g_project->_->fonts;
	case META_CATEGORY_SOUND:
		return g_project->_->sounds;
	case META_CATEGORY_LAYER:
		return g_project->_->layers;
	case META_CATEGORY_OBJECT:
		return g_project->_->paint_objects;
	default:
		return NULL;
	}
}

char *meta_category_item_name(meta_category_t category, void *item) {
	switch (category) {
	case META_CATEGORY_TEXTURE:
		return ((asset_t *)item)->name;
	case META_CATEGORY_MATERIAL:
		return ((slot_material_t *)item)->canvas->name;
	case META_CATEGORY_BRUSH:
		return ((slot_brush_t *)item)->canvas->name;
	case META_CATEGORY_FONT:
		return ((slot_font_t *)item)->name;
	case META_CATEGORY_SOUND:
		return ((slot_sound_t *)item)->name;
	default:
		return "";
	}
}

// Called every frame, the array is reused
i32_array_t *asset_tray_filter(meta_category_t tray, char *search, bool tags) {
	static i32_array_t *filtered_of_tray[META_CATEGORY_COUNT];
	any_array_t        *items    = meta_category_items(tray);
	i32_array_t        *filtered = filtered_of_tray[tray];
	if (filtered == NULL) {
		filtered               = i32_array_create(0);
		filtered_of_tray[tray] = filtered;
	}
	filtered->length = 0;
	for (i32 i = 0; i < items->length; ++i) {
		if (tags && !ui_asset_tags_visible(tray, i)) {
			continue;
		}
		bool shown = search == NULL || string_equals(search, "");
		if (!shown) {
			char *name = to_lower_case(meta_category_item_name(tray, items->buffer[i]));
			shown      = string_index_of(name, search) >= 0;
			free(name);
		}
		if (shown) {
			i32_array_push(filtered, i);
		}
	}
	return filtered;
}

void asset_tray_begin(meta_category_t tray, char *search, i32_array_t *visible) {
	if (search != NULL) {
		asset_selection_sync_filter(tray, search);
	}
	asset_selection_select_all(tray, visible);
	asset_selection_marquee_begin();
}

void asset_tray_end(meta_category_t tray) {
	asset_selection_marquee_end(tray);
}

static u32 asset_tray_mix(u32 a, u32 b, f32 t) {
	u32 result = 0xff000000;
	for (i32 shift = 0; shift <= 16; shift += 8) {
		f32 ca = (f32)((a >> shift) & 0xff);
		f32 cb = (f32)((b >> shift) & 0xff);
		result |= (u32)(ca + (cb - ca) * t + 0.5f) << shift;
	}
	return result;
}

// Opaque colours: ui_rect_round blends a translucent colour wrongly in its corners
static void asset_tray_frame_colors(u32 bg_col, u32 text_col, u32 highlight_col, bool active, u32 *plate, u32 *ring) {
	*ring  = asset_tray_mix(highlight_col, text_col, active ? 0.5f : 0.34f);
	*plate = asset_tray_mix(bg_col, highlight_col, active ? 0.15f : 0.08f);
}

static f32 asset_tray_ring_thickness(bool active, f32 scale) {
	return (active ? 2.0f : 1.0f) * scale;
}

static void asset_tray_plate_rect(f32 ox, f32 oy, f32 x, f32 y, f32 w, f32 h, f32 scale, f32 thickness, i32 *px, i32 *py, i32 *pw, i32 *ph) {
	*px = (i32)(ox + x * scale - thickness / 2.0f) + 1;
	*py = (i32)(oy + y * scale - thickness / 2.0f) + 1;
	*pw = (i32)(w * scale + thickness) - 2;
	*ph = (i32)(h * scale + thickness) - 2;
}

// Drawn before the preview, the ring after it: the opaque plate would hide a square preview, a full preview would cover the ring
void asset_tray_plate_draw(meta_category_t tray, void *item, f32 cell_x, f32 cell_y, f32 x, f32 y, f32 w, f32 h) {
	bool active = asset_selection_active(tray) == item;
	if (!active && !asset_selection_contains(tray, item)) {
		return;
	}
	u32 plate_col;
	u32 ring_col;
	asset_tray_frame_colors(g_theme->WINDOW_BG_COL, g_theme->TEXT_COL, g_theme->HIGHLIGHT_COL, active, &plate_col, &ring_col);
	i32 px, py, pw, ph;
	asset_tray_plate_rect(cell_x, cell_y, x, y, w, h, UI_SCALE(), asset_tray_ring_thickness(active, UI_SCALE()), &px, &py, &pw, &ph);
	draw_set_color(plate_col);
	ui_draw_rect(true, false, px, py, pw, ph);
	draw_set_color(0xffffffff);
}

void asset_tray_ring_draw(meta_category_t tray, void *item, f32 cell_x, f32 cell_y, f32 x, f32 y, f32 w, f32 h) {
	bool active = asset_selection_active(tray) == item;
	if (!active && !asset_selection_contains(tray, item)) {
		return;
	}
	u32 plate_col;
	u32 ring_col;
	asset_tray_frame_colors(g_theme->WINDOW_BG_COL, g_theme->TEXT_COL, g_theme->HIGHLIGHT_COL, active, &plate_col, &ring_col);
	f32 _x   = g_ui->_x;
	f32 _y   = g_ui->_y;
	g_ui->_x = cell_x;
	g_ui->_y = cell_y;
	ui_rect_round(x, y, w, h, ring_col, asset_tray_ring_thickness(active, UI_SCALE()));
	g_ui->_x = _x;
	g_ui->_y = _y;
}

void *asset_tray_press(meta_category_t tray, void *item, i32_array_t *visible, bool *can_drag) {
	*can_drag = asset_selection_press(tray, item, visible);
	return asset_selection_primary_item();
}

bool asset_tray_drag_begin(f32 uix, f32 uiy) {
	base_drag_off_x        = -(mouse_x - uix - g_ui->_window_x - 3);
	base_drag_off_y        = -(mouse_y - uiy - g_ui->_window_y + 1);
	bool double_click      = sys_time() - g_context->select_time < 0.2;
	g_context->select_time = sys_time();
	return double_click;
}

void asset_tray_delete_selected(meta_category_t tray, void (*delete_item)(void *), bool (*can_delete)(void *), i32 keep, bool grouped) {
	any_array_t *selected = asset_selection_get(tray);
	any_array_t *items    = meta_category_items(tray);
	if (grouped) {
		history_group_begin();
	}
	for (i32 i = 0; i < selected->length && items->length > keep; ++i) {
		if (can_delete == NULL || can_delete(selected->buffer[i])) {
			delete_item(selected->buffer[i]);
		}
	}
	if (grouped) {
		history_group_end();
	}
	array_delete(selected);
}

void asset_tray_duplicate_selected(meta_category_t tray, void *(*duplicate)(void *), void (*set_active)(void *)) {
	any_array_t *sources = asset_selection_get(tray);
	any_array_t *copies  = any_array_create_from_raw((void *[]){}, 0);
	void        *active  = asset_selection_active(tray);
	void        *primary = NULL;
	void        *last    = NULL;
	history_group_begin();
	for (i32 i = 0; i < sources->length; ++i) {
		last = duplicate(sources->buffer[i]);
		any_array_push(copies, last);
		if (sources->buffer[i] == active) {
			primary = last;
		}
	}
	history_group_end();
	if (primary != NULL && primary != last) {
		set_active(primary);
	}
	if (copies->length > 1) {
		asset_selection_set(tray, copies, asset_selection_active(tray));
	}
	array_delete(sources);
	array_delete(copies);
}
