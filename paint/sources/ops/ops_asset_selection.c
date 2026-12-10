
#include "../global.h"

static meta_category_t asset_selection_tray        = META_CATEGORY_NONE;
static any_array_t    *asset_selection_items       = NULL;
static void           *asset_selection_anchor      = NULL;
static void           *asset_selection_primary     = NULL;
static bool            asset_selection_primary_set = false;
static void           *asset_selection_collapse_to = NULL;
static char           *asset_selection_filters[META_CATEGORY_COUNT];

// The trays check every drawn item against the selection each frame, which can hold hundreds of items
typedef struct {
	void **slots;
	i32    cap;
	i32    count;
} asset_set_t;

static i32 asset_set_slot(void *item, i32 cap) {
	return (i32)((((u64)(uintptr_t)item) * 0x9E3779B97F4A7C15ull) >> 40) & (cap - 1);
}

static void asset_set_clear(asset_set_t *set) {
	free(set->slots);
	set->slots = NULL;
	set->cap   = 0;
	set->count = 0;
}

static bool asset_set_has(asset_set_t *set, void *item) {
	if (set->cap == 0 || item == NULL) {
		return false;
	}
	for (i32 i = asset_set_slot(item, set->cap); set->slots[i] != NULL; i = (i + 1) & (set->cap - 1)) {
		if (set->slots[i] == item) {
			return true;
		}
	}
	return false;
}

static void asset_set_add(asset_set_t *set, void *item) {
	if (item == NULL || asset_set_has(set, item)) {
		return;
	}
	if ((set->count + 1) * 2 > set->cap) {
		void **old     = set->slots;
		i32    old_cap = set->cap;
		set->cap       = old_cap == 0 ? 16 : old_cap * 2;
		set->slots     = calloc(set->cap, sizeof(void *));
		set->count     = 0;
		for (i32 i = 0; i < old_cap; ++i) {
			if (old[i] != NULL) {
				asset_set_add(set, old[i]);
			}
		}
		free(old);
	}
	i32 i = asset_set_slot(item, set->cap);
	while (set->slots[i] != NULL) {
		i = (i + 1) & (set->cap - 1);
	}
	set->slots[i] = item;
	set->count++;
}

static asset_set_t asset_set_from(any_array_t *items) {
	asset_set_t set = {NULL, 0, 0};
	for (i32 i = 0; i < items->length; ++i) {
		asset_set_add(&set, items->buffer[i]);
	}
	return set;
}

static asset_set_t asset_selection_lookup;
static bool        asset_selection_lookup_valid = false;

static void asset_selection_push(void *item) {
	any_array_push(asset_selection_items, item);
	if (asset_selection_lookup_valid) {
		asset_set_add(&asset_selection_lookup, item);
	}
}

void *asset_selection_active(meta_category_t tray) {
	switch (tray) {
	case META_CATEGORY_TEXTURE:
		return g_context->texture;
	case META_CATEGORY_MATERIAL:
		return g_context->material;
	case META_CATEGORY_BRUSH:
		return g_context->brush;
	case META_CATEGORY_FONT:
		return g_context->font;
	case META_CATEGORY_SOUND:
		return g_context->sound;
	default:
		return NULL;
	}
}

void asset_selection_clear() {
	asset_selection_tray = META_CATEGORY_NONE;
	if (asset_selection_items == NULL) {
		asset_selection_items = any_array_create_from_raw((void *[]){}, 0);
	}
	asset_selection_items->length = 0; // The marquee clears it every frame
	asset_selection_lookup_valid  = false;
	asset_selection_anchor        = NULL;
	asset_selection_primary       = NULL;
	asset_selection_primary_set   = false;
	asset_selection_collapse_to   = NULL;
}

static void asset_selection_set_primary(void *item) {
	asset_selection_primary     = item;
	asset_selection_primary_set = false;
}

static void asset_selection_select_only(meta_category_t tray, void *item) {
	asset_selection_clear();
	asset_selection_tray = tray;
	asset_selection_push(item);
	asset_selection_anchor = item;
	asset_selection_set_primary(item);
}

static void asset_selection_begin(meta_category_t tray, i32_array_t *visible) {
	if (asset_selection_tray == tray && asset_selection_items->length > 0) {
		return;
	}
	void *active = asset_selection_active(tray);
	i32   index  = active != NULL ? array_index_of(meta_category_items(tray), active) : -1;
	asset_selection_clear();
	asset_selection_tray = tray;
	if (index >= 0 && (visible == NULL || i32_array_index_of(visible, index) >= 0)) {
		asset_selection_push(active);
		asset_selection_anchor = active;
		asset_selection_set_primary(active);
	}
}

static bool asset_selection_has(void *item) {
	if (asset_selection_items == NULL) {
		return false;
	}
	if (!asset_selection_lookup_valid) {
		asset_set_clear(&asset_selection_lookup);
		asset_selection_lookup       = asset_set_from(asset_selection_items);
		asset_selection_lookup_valid = true;
	}
	return asset_set_has(&asset_selection_lookup, item);
}

bool asset_selection_contains(meta_category_t tray, void *item) {
	return asset_selection_tray == tray && asset_selection_has(item);
}

static i32 asset_selection_count(meta_category_t tray) {
	if (asset_selection_tray != tray || asset_selection_items->length == 0) {
		return asset_selection_active(tray) != NULL ? 1 : 0;
	}
	return asset_selection_items->length;
}

void *asset_selection_primary_item() {
	return asset_selection_primary;
}

any_array_t *asset_selection_get(meta_category_t tray) {
	any_array_t *result  = any_array_create_from_raw((void *[]){}, 0);
	any_array_t *items   = meta_category_items(tray);
	asset_set_t  in_tray = asset_set_from(items);
	if (asset_selection_tray == tray) {
		for (i32 i = 0; i < asset_selection_items->length; ++i) {
			if (asset_set_has(&in_tray, asset_selection_items->buffer[i])) {
				any_array_push(result, asset_selection_items->buffer[i]);
			}
		}
	}
	if (result->length == 0) {
		void *active = asset_selection_active(tray);
		if (active != NULL && asset_set_has(&in_tray, active)) {
			any_array_push(result, active);
		}
	}
	asset_set_clear(&in_tray);
	return result;
}

any_array_t *asset_selection_get_tray_order(meta_category_t tray) {
	any_array_t *selected = asset_selection_get(tray);
	any_array_t *items    = meta_category_items(tray);
	any_array_t *result   = any_array_create_from_raw((void *[]){}, 0);
	asset_set_t  chosen   = asset_set_from(selected);
	for (i32 i = 0; i < items->length; ++i) {
		if (asset_set_has(&chosen, items->buffer[i])) {
			any_array_push(result, items->buffer[i]);
		}
	}
	asset_set_clear(&chosen);
	return result;
}

any_array_t *asset_selection_drag_items(meta_category_t tray, void *item, bool tray_order) {
	if (asset_selection_contains(tray, item)) {
		return tray_order ? asset_selection_get_tray_order(tray) : asset_selection_get(tray);
	}
	any_array_t *result = any_array_create_from_raw((void *[]){}, 0);
	if (array_index_of(meta_category_items(tray), item) >= 0) {
		any_array_push(result, item);
	}
	return result;
}

i32_array_t *asset_selection_drag_indices(meta_category_t tray, void *item) {
	any_array_t *moving  = asset_selection_drag_items(tray, item, false);
	i32_array_t *indices = i32_array_create_from_raw((i32[]){}, 0);
	for (i32 i = 0; i < moving->length; ++i) {
		i32_array_push(indices, array_index_of(meta_category_items(tray), moving->buffer[i]));
	}
	return indices;
}

static void asset_selection_add_range(meta_category_t tray, void *from, void *to, i32_array_t *visible) {
	any_array_t *items = meta_category_items(tray);
	i32          count = visible != NULL ? visible->length : items->length;
	i32          a     = -1;
	i32          b     = -1;
	for (i32 i = 0; i < count; ++i) {
		void *item = items->buffer[visible != NULL ? visible->buffer[i] : i];
		if (item == from) {
			a = i;
		}
		if (item == to) {
			b = i;
		}
	}
	if (b == -1) {
		return;
	}
	if (a == -1) {
		a = b;
	}
	i32 step = b >= a ? 1 : -1;
	for (i32 i = a;; i += step) {
		void *item = items->buffer[visible != NULL ? visible->buffer[i] : i];
		if (!asset_selection_has(item)) {
			asset_selection_push(item);
		}
		if (i == b) {
			break;
		}
	}
}

bool asset_selection_press(meta_category_t tray, void *item, i32_array_t *visible) {
	asset_selection_collapse_to = NULL;
	bool ctrl                   = g_ui->is_ctrl_down;
	bool shift                  = g_ui->is_shift_down;

	if (shift) {
		asset_selection_begin(tray, visible);
		void *anchor = asset_selection_anchor != NULL ? asset_selection_anchor : item;
		if (!ctrl) {
			asset_selection_items->length = 0;
			asset_selection_lookup_valid  = false;
		}
		asset_selection_add_range(tray, anchor, item, visible);
		asset_selection_anchor = anchor;
		asset_selection_set_primary(item);
		return false;
	}

	if (ctrl) {
		asset_selection_begin(tray, visible);
		if (asset_selection_has(item)) {
			if (asset_selection_items->length > 1) {
				array_remove(asset_selection_items, item);
				asset_selection_lookup_valid = false;
				if (asset_selection_primary == item) {
					asset_selection_set_primary(asset_selection_items->buffer[asset_selection_items->length - 1]);
				}
			}
		}
		else {
			asset_selection_push(item);
			asset_selection_set_primary(item);
		}
		asset_selection_anchor = item;
		return false;
	}

	if (asset_selection_contains(tray, item) && asset_selection_items->length > 1) {
		asset_selection_collapse_to = item;
		asset_selection_set_primary(item);
		return true;
	}

	asset_selection_select_only(tray, item);
	return true;
}

void asset_selection_context(meta_category_t tray, void *item) {
	asset_selection_collapse_to = NULL;
	if (asset_selection_contains(tray, item)) {
		asset_selection_set_primary(item);
	}
	else {
		asset_selection_select_only(tray, item);
	}
}

void asset_selection_set(meta_category_t tray, any_array_t *items, void *primary) {
	asset_selection_clear();
	asset_selection_tray = tray;
	for (i32 i = 0; i < items->length; ++i) {
		asset_selection_push(items->buffer[i]);
	}
	asset_selection_anchor = primary;
	asset_selection_set_primary(primary);
}

void asset_selection_select_all(meta_category_t tray, i32_array_t *visible) {
	if (!g_ui->is_ctrl_down || !g_ui->is_key_pressed || g_ui->key_code != KEY_CODE_A || g_ui->is_typing) {
		return;
	}
	if (!ui_input_in_rect(g_ui->_window_x, g_ui->_window_y, g_ui->_window_w, g_ui->_window_h)) {
		return;
	}
	any_array_t *items = meta_category_items(tray);
	i32          count = visible != NULL ? visible->length : items->length;
	if (count == 0) {
		return;
	}
	g_ui->is_key_pressed = false;
	void *active         = asset_selection_active(tray);
	asset_selection_clear();
	asset_selection_tray = tray;
	for (i32 i = 0; i < count; ++i) {
		asset_selection_push(items->buffer[visible != NULL ? visible->buffer[i] : i]);
	}
	void *primary          = active != NULL && asset_selection_has(active) ? active : asset_selection_items->buffer[0];
	asset_selection_anchor = primary;
	asset_selection_set_primary(primary);
	ui_dock_redraw(TAB_AREA_SIDEBAR1);
}

static any_array_t    *asset_marquee_items  = NULL;
static f32_array_t    *asset_marquee_cells  = NULL;
static any_array_t    *asset_marquee_base   = NULL;
static meta_category_t asset_marquee_tray   = META_CATEGORY_NONE;
static void           *asset_marquee_window = NULL; // A tray can be shown in two windows
static bool            asset_marquee_active = false;
static bool            asset_marquee_moved  = false;
static f32             asset_marquee_x      = 0.0;
static f32             asset_marquee_y      = 0.0;

void asset_selection_marquee_begin() {
	if (asset_marquee_items != NULL) {
		array_delete(asset_marquee_items);
		array_delete(asset_marquee_cells);
	}
	asset_marquee_items = any_array_create_from_raw((void *[]){}, 0);
	asset_marquee_cells = f32_array_create_from_raw((f32[]){}, 0);
}

void asset_selection_marquee_cell(void *item, f32 x, f32 y, f32 w, f32 h) {
	any_array_push(asset_marquee_items, item);
	f32_array_push(asset_marquee_cells, g_ui->_window_x + x);
	f32_array_push(asset_marquee_cells, g_ui->_window_y + y);
	f32_array_push(asset_marquee_cells, w);
	f32_array_push(asset_marquee_cells, h);
}

static bool asset_marquee_press_on_item(f32 px, f32 py) {
	for (i32 i = 0; i < asset_marquee_items->length; ++i) {
		f32 *c = &asset_marquee_cells->buffer[i * 4];
		if (px >= c[0] && px < c[0] + c[2] && py >= c[1] && py < c[1] + c[3]) {
			return true;
		}
	}
	return false;
}

void asset_selection_marquee_end(meta_category_t tray) {
	if (asset_marquee_items == NULL) {
		return;
	}
	if (asset_marquee_active && (asset_marquee_tray != tray || asset_marquee_window != g_ui->current_window)) {
		return; // Another tray or window is being drawn
	}

	if (!asset_marquee_active) {
		f32 px = g_ui->input_started_x;
		f32 py = g_ui->input_started_y;
		// Materials and Brushes draw their node params right below the item rows: a press there never starts a marquee
		f32  items_bottom = tray == META_CATEGORY_MATERIAL || tray == META_CATEGORY_BRUSH
		                        ? math_min(g_ui->_window_y + g_ui->_window_h, g_ui->_window_y + g_ui->_y)
		                        : g_ui->_window_y + g_ui->_window_h;
		bool inside       = px >= g_ui->_window_x && px < g_ui->_window_x + g_ui->_window_w - UI_SCROLL_W() && py >= g_ui->_window_y + g_ui->window_header_h &&
		                    py < items_bottom;
		if (g_ui->input_started && g_ui->enabled && g_ui->input_enabled && !g_ui->is_typing && !base_is_dragging && inside &&
		    !asset_marquee_press_on_item(px, py)) {
			asset_marquee_active = true;
			asset_marquee_moved  = false;
			asset_marquee_tray   = tray;
			asset_marquee_window = g_ui->current_window;
			asset_marquee_x      = px;
			asset_marquee_y      = py;
			array_delete(asset_marquee_base);
			asset_marquee_base = asset_selection_get(tray);
		}
		return;
	}

	if (!mouse_down("left")) {
		asset_marquee_active = false;
		return;
	}

	f32 mx = g_ui->input_x;
	f32 my = g_ui->input_y;
	if (!asset_marquee_moved && (math_abs(mx - asset_marquee_x) > 4 * UI_SCALE() || math_abs(my - asset_marquee_y) > 4 * UI_SCALE())) {
		asset_marquee_moved = true;
	}
	if (!asset_marquee_moved) {
		return;
	}

	f32 x0 = math_max(math_min(asset_marquee_x, mx), g_ui->_window_x);
	f32 y0 = math_max(math_min(asset_marquee_y, my), g_ui->_window_y + g_ui->window_header_h);
	f32 x1 = math_min(math_max(asset_marquee_x, mx), g_ui->_window_x + g_ui->_window_w);
	f32 y1 = math_min(math_max(asset_marquee_y, my), g_ui->_window_y + g_ui->_window_h);

	any_array_t *hit = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < asset_marquee_items->length; ++i) {
		f32 *c = &asset_marquee_cells->buffer[i * 4];
		if (c[0] < x1 && c[0] + c[2] > x0 && c[1] < y1 && c[1] + c[3] > y0) {
			any_array_push(hit, asset_marquee_items->buffer[i]);
		}
	}

	void        *active   = asset_selection_active(tray);
	any_array_t *items    = any_array_create_from_raw((void *[]){}, 0);
	asset_set_t  hit_set  = asset_set_from(hit);
	asset_set_t  base_set = asset_set_from(asset_marquee_base);
	asset_set_t  taken    = {NULL, 0, 0};
	if (g_ui->is_shift_down) {
		for (i32 i = 0; i < asset_marquee_base->length; ++i) {
			any_array_push(items, asset_marquee_base->buffer[i]);
			asset_set_add(&taken, asset_marquee_base->buffer[i]);
		}
		for (i32 i = 0; i < hit->length; ++i) {
			if (!asset_set_has(&taken, hit->buffer[i])) {
				any_array_push(items, hit->buffer[i]);
				asset_set_add(&taken, hit->buffer[i]);
			}
		}
	}
	else if (g_ui->is_ctrl_down) {
		for (i32 i = 0; i < asset_marquee_base->length; ++i) {
			if (!asset_set_has(&hit_set, asset_marquee_base->buffer[i])) {
				any_array_push(items, asset_marquee_base->buffer[i]);
				asset_set_add(&taken, asset_marquee_base->buffer[i]);
			}
		}
		for (i32 i = 0; i < hit->length; ++i) {
			if (!asset_set_has(&base_set, hit->buffer[i])) {
				any_array_push(items, hit->buffer[i]);
				asset_set_add(&taken, hit->buffer[i]);
			}
		}
	}
	else {
		for (i32 i = 0; i < hit->length; ++i) {
			any_array_push(items, hit->buffer[i]);
			asset_set_add(&taken, hit->buffer[i]);
		}
	}
	if (active != NULL && !asset_set_has(&taken, active) && array_index_of(asset_marquee_items, active) >= 0) {
		any_array_push(items, active);
	}
	asset_set_clear(&hit_set);
	asset_set_clear(&base_set);
	asset_set_clear(&taken);
	array_delete(hit);

	asset_selection_clear();
	asset_selection_tray = tray;
	for (i32 i = 0; i < items->length; ++i) {
		asset_selection_push(items->buffer[i]);
	}
	array_delete(items);
	asset_selection_anchor = active;
	asset_selection_set_primary(active);

	u32 c = g_theme->HIGHLIGHT_COL;
	draw_set_color((c & 0x00ffffff) | 0x30000000);
	draw_filled_rect(x0 - g_ui->_window_x, y0 - g_ui->_window_y, x1 - x0, y1 - y0);
	draw_set_color((c & 0x00ffffff) | 0xb0000000);
	draw_rect(x0 - g_ui->_window_x, y0 - g_ui->_window_y, x1 - x0, y1 - y0, 1.0);
	draw_set_color(0xffffffff);
	if (g_ui->current_window != NULL) {
		g_ui->current_window->redraws = 2;
	}
}

void asset_selection_sync_filter(meta_category_t tray, char *search) {
	char *last = asset_selection_filters[tray];
	if (last != NULL && string_equals(last, search)) {
		return;
	}
	asset_selection_filters[tray] = string_copy(search);
	free(last);
	if (last != NULL && asset_selection_tray == tray) {
		asset_selection_clear();
	}
}

static void *asset_selection_dragged_item(meta_category_t *tray) {
	if (base_drag_asset != NULL) {
		*tray = META_CATEGORY_TEXTURE;
		return base_drag_asset;
	}
	if (base_drag_material != NULL) {
		*tray = META_CATEGORY_MATERIAL;
		return base_drag_material;
	}
	if (base_drag_brush != NULL) {
		*tray = META_CATEGORY_BRUSH;
		return base_drag_brush;
	}
	if (base_drag_font != NULL) {
		*tray = META_CATEGORY_FONT;
		return base_drag_font;
	}
	if (base_drag_sound != NULL) {
		*tray = META_CATEGORY_SOUND;
		return base_drag_sound;
	}
	*tray = META_CATEGORY_NONE;
	return NULL;
}

i32 asset_selection_drag_count() {
	meta_category_t tray;
	void           *item = asset_selection_dragged_item(&tray);
	if (item == NULL || !asset_selection_contains(tray, item)) {
		return item != NULL ? 1 : 0;
	}
	return asset_selection_count(tray);
}

static void asset_selection_cancel_drag() {
	base_drag_asset    = NULL;
	base_drag_material = NULL;
	base_drag_brush    = NULL;
	base_drag_font     = NULL;
	base_drag_sound    = NULL;
	base_is_dragging   = false;
}

// Called twice per frame: a delete or undo shortcut can free the dragged item's image after the drop handling
void asset_selection_validate_drag() {
	meta_category_t drag_tray;
	void           *dragged = asset_selection_dragged_item(&drag_tray);
	if (dragged != NULL && array_index_of(meta_category_items(drag_tray), dragged) == -1) {
		asset_selection_cancel_drag();
	}
}

void asset_selection_update() {
	if (asset_selection_items == NULL) {
		asset_selection_clear();
	}

	asset_selection_validate_drag();

	if (asset_selection_collapse_to != NULL && !mouse_down("left")) {
		if (!base_is_dragging && asset_selection_has(asset_selection_collapse_to)) {
			asset_selection_select_only(asset_selection_tray, asset_selection_collapse_to);
			asset_selection_primary_set = true;
		}
		asset_selection_collapse_to = NULL;
	}

	if (asset_selection_tray == META_CATEGORY_NONE) {
		return;
	}

	any_array_t *items   = meta_category_items(asset_selection_tray);
	asset_set_t  in_tray = asset_set_from(items);
	for (i32 i = asset_selection_items->length - 1; i >= 0; --i) {
		if (!asset_set_has(&in_tray, asset_selection_items->buffer[i])) {
			array_splice(asset_selection_items, i, 1);
			asset_selection_lookup_valid = false;
		}
	}
	asset_set_clear(&in_tray);

	void *active = asset_selection_active(asset_selection_tray);
	if (active == asset_selection_primary) {
		asset_selection_primary_set = true;
	}
	else if (asset_selection_primary_set || !asset_selection_has(asset_selection_primary)) {
		asset_selection_clear();
	}
}

void asset_selection_reorder(any_array_t *items, any_array_t *moving, i32 drop_pos, void (*on_move)(i32, i32)) {
	any_array_t *order     = any_array_create_from_raw((void *[]){}, 0);
	asset_set_t  moving_in = asset_set_from(moving);
	for (i32 i = 0; i <= items->length; ++i) {
		if (i == drop_pos) {
			for (i32 j = 0; j < items->length; ++j) {
				if (asset_set_has(&moving_in, items->buffer[j])) {
					any_array_push(order, items->buffer[j]);
				}
			}
		}
		if (i < items->length && !asset_set_has(&moving_in, items->buffer[i])) {
			any_array_push(order, items->buffer[i]);
		}
	}
	asset_set_clear(&moving_in);

	// Single moves keep the index remapping of each tray (on_move) valid
	for (i32 to = 0; to < order->length; ++to) {
		i32 from = array_index_of(items, order->buffer[to]);
		if (from != to) {
			void *item = items->buffer[from];
			array_splice(items, from, 1);
			array_insert(items, to, item);
			if (on_move != NULL) {
				on_move(from, to);
			}
		}
	}
	array_delete(order);
}

// taken holds lower case paths: the files are written later, and macOS and Windows ignore case
char *asset_selection_unique_path(char *dir, char *name, char *ext, string_array_t *taken) {
	char *path = string("%s%s%s.%s", dir, PATH_SEP, name, ext);
	for (i32 i = 1; iron_file_exists(path) || (taken != NULL && string_array_index_of(taken, to_lower_case(path)) >= 0); ++i) {
		path = string("%s%s%s.%03d.%s", dir, PATH_SEP, name, i, ext);
	}
	if (taken != NULL) {
		string_array_push(taken, to_lower_case(path));
	}
	return path;
}
