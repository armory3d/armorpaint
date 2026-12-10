
#include "../global.h"

static meta_category_t box_asset_details_category = META_CATEGORY_TEXTURE;
static any_array_t    *box_asset_details_items    = NULL;
static char           *box_asset_details_input    = "";
static char           *box_asset_details_name     = "";
static i32_array_t    *box_asset_details_hints    = NULL; // Last known index of each item: a selection of hundreds is looked up many times a frame

static string_array_t *box_asset_details_tag_list  = NULL;
static i32_array_t    *box_asset_details_tag_have  = NULL;
static u64             box_asset_details_tag_hash  = 0;
static i32             box_asset_details_tag_frame = -1;
static bool            box_asset_details_tag_valid = false;

static i32 box_asset_details_count() {
	return box_asset_details_items != NULL ? box_asset_details_items->length : 0;
}

static bool box_asset_details_multi() {
	return box_asset_details_count() > 1;
}

static i32 box_asset_details_index(i32 i) {
	void *item = box_asset_details_items->buffer[i];
	i32   hint = box_asset_details_hints->buffer[i];
	if (hint >= 0 && hint < meta_count(box_asset_details_category) && meta_item(box_asset_details_category, hint) == item) {
		return hint;
	}
	hint                               = meta_item_index(box_asset_details_category, item);
	box_asset_details_hints->buffer[i] = hint;
	return hint;
}

static meta_t *box_asset_details_peek(i32 i) {
	return meta_peek(box_asset_details_category, box_asset_details_index(i));
}

static meta_t *box_asset_details_meta(i32 i) {
	return meta_get(box_asset_details_category, box_asset_details_index(i));
}

static void box_asset_details_refresh() {
	for (i32 i = box_asset_details_count() - 1; i >= 0; --i) {
		if (box_asset_details_index(i) == -1) {
			array_splice(box_asset_details_items, i, 1);
			i32_array_splice(box_asset_details_hints, i, 1);
		}
	}
}

static any_array_t *box_asset_details_snapshot() {
	any_array_t *prev = any_array_create(0);
	for (i32 i = 0; i < box_asset_details_count(); ++i) {
		any_array_push(prev, meta_copy(box_asset_details_peek(i)));
	}
	return prev;
}

static bool box_asset_details_same(meta_t *a, meta_t *b) {
	i32 na = a != NULL && a->tags != NULL ? a->tags->length : 0;
	i32 nb = b != NULL && b->tags != NULL ? b->tags->length : 0;
	if (na != nb) {
		return false;
	}
	for (i32 i = 0; i < na; ++i) {
		if (!string_equals(a->tags->buffer[i], b->tags->buffer[i])) {
			return false;
		}
	}
	return true;
}

static void box_asset_details_push_edit(any_array_t *prev) {
	history_group_begin();
	for (i32 i = 0; i < prev->length; ++i) {
		if (box_asset_details_same(prev->buffer[i], box_asset_details_peek(i))) {
			meta_free(prev->buffer[i]);
		}
		else {
			history_edit_meta(box_asset_details_category, box_asset_details_index(i), prev->buffer[i]);
		}
	}
	history_group_end();
	array_delete(prev);
}

static bool box_asset_details_has_name() {
	return box_asset_details_category == META_CATEGORY_MATERIAL || box_asset_details_category == META_CATEGORY_BRUSH;
}

static char *box_asset_details_current_name() {
	return meta_item_name(box_asset_details_category, box_asset_details_index(0));
}

static void box_asset_details_commit_name() {
	if (!box_asset_details_has_name()) {
		return;
	}
	i32  index   = box_asset_details_index(0);
	bool renamed = box_asset_details_category == META_CATEGORY_MATERIAL ? slot_material_rename(g_project->_->materials->buffer[index], box_asset_details_name)
	                                                                    : slot_brush_rename(g_project->_->brushes->buffer[index], box_asset_details_name);
	if (renamed) {
		base_redraw_ui();
		ui_nodes_hwnd->redraws = 2;
	}
	box_asset_details_name = string_copy(box_asset_details_current_name());
}

static void box_asset_details_draw_name() {
	ui_id_t name_id = ui_widget_id(&box_asset_details_name, UI_ID_TEXT);
	if (g_ui->text_selected_id != name_id) {
		box_asset_details_name = box_asset_details_current_name();
	}
	ui_set_next_id((ui_id_t)&box_asset_details_name);
	ui_text_input(&box_asset_details_name, tr("Name"), UI_ALIGN_LEFT, true, false);
	if (ui_item_changed()) { // The field hands over its text only when the edit ends
		box_asset_details_commit_name();
	}
}

static void box_asset_details_tags_update() {
	if (box_asset_details_tag_valid && box_asset_details_tag_frame == g_context->frame) {
		return;
	}
	u64 hash = 0xcbf29ce484222325ull ^ (u64)box_asset_details_count();
	for (i32 i = 0; i < box_asset_details_count(); ++i) {
		hash = ui_asset_tags_hash(box_asset_details_peek(i), hash);
	}
	box_asset_details_tag_frame = g_context->frame;
	if (box_asset_details_tag_valid && box_asset_details_tag_hash == hash) {
		return;
	}
	for (i32 i = 0; box_asset_details_tag_list != NULL && i < box_asset_details_tag_list->length; ++i) {
		free(box_asset_details_tag_list->buffer[i]);
	}
	array_delete(box_asset_details_tag_list);
	array_delete(box_asset_details_tag_have);
	box_asset_details_tag_list = string_array_create(0);
	box_asset_details_tag_have = i32_array_create(0);
	string_array_t *lower      = string_array_create(0);
	i32_array_t    *last_item  = i32_array_create(0);
	for (i32 i = 0; i < box_asset_details_count(); ++i) {
		meta_t *m = box_asset_details_peek(i);
		for (i32 j = 0; m != NULL && m->tags != NULL && j < m->tags->length; ++j) {
			char *t = m->tags->buffer[j];
			char *l = meta_lower_tmp(t);
			i32   k = string_array_index_of(lower, l);
			if (k < 0) {
				string_array_push(box_asset_details_tag_list, string_copy(t));
				string_array_push(lower, l);
				i32_array_push(box_asset_details_tag_have, 0);
				i32_array_push(last_item, -1);
				k = lower->length - 1;
			}
			if (last_item->buffer[k] != i) {
				last_item->buffer[k] = i;
				box_asset_details_tag_have->buffer[k]++;
			}
		}
	}
	array_delete(lower);
	array_delete(last_item);
	box_asset_details_tag_hash  = hash;
	box_asset_details_tag_valid = true;
}

static i32 box_asset_details_tag_count() {
	box_asset_details_tags_update();
	return box_asset_details_tag_list->length;
}

static void box_asset_details_set_tag(char *tag, bool add) {
	any_array_t *prev = box_asset_details_snapshot();
	for (i32 i = 0; i < box_asset_details_count(); ++i) {
		if (add) {
			meta_add_tag(box_asset_details_meta(i), tag);
		}
		else {
			meta_remove_tag(box_asset_details_peek(i), tag);
		}
	}
	box_asset_details_push_edit(prev);
	box_asset_details_tag_valid = false;
	base_redraw_ui();
}

static void box_asset_details_draw_tags() {
	ui_text(tr("Tags"), UI_ALIGN_LEFT, 0x00000000);

	box_asset_details_tags_update();
	string_array_t *tags = box_asset_details_tag_list;
	i32             n    = box_asset_details_count();
	char           *edit = NULL;
	bool            add  = false;
	for (i32 i = 0; i < tags->length; ++i) {
		char *t    = tags->buffer[i];
		i32   have = box_asset_details_tag_have->buffer[i];
		if (have == n) {
			f32_array_t *row = f32_array_create_from_raw_tmp(
			    (f32[]){
			        7 / 8.0,
			        1 / 8.0,
			    },
			    2);
			ui_row(row);
			ui_text(t, UI_ALIGN_LEFT, 0x00000000);
		}
		else {
			f32_array_t *row = f32_array_create_from_raw_tmp(
			    (f32[]){
			        6 / 8.0,
			        1 / 8.0,
			        1 / 8.0,
			    },
			    3);
			ui_row(row);
			i32 text_col      = g_theme->TEXT_COL;
			g_theme->TEXT_COL = g_theme->LABEL_COL;
			ui_text(string_tmp("%s (%d/%d)", t, have, n), UI_ALIGN_LEFT, 0x00000000);
			g_theme->TEXT_COL = text_col;
			if (ui_button(tr("+"), UI_ALIGN_CENTER, "")) {
				edit = t;
				add  = true;
			}
			if (g_ui->is_hovered) {
				ui_tooltip(tr("Add to all"));
			}
		}
		if (ui_button(tr("X"), UI_ALIGN_CENTER, "")) {
			edit = t;
			add  = false;
		}
	}
	if (edit != NULL) {
		char *tag = string_copy(edit); // The tag list is rebuilt
		box_asset_details_set_tag(tag, add);
		free(tag);
	}

	f32_array_t *row = f32_array_create_from_raw_tmp(
	    (f32[]){
	        2 / 3.0,
	        1 / 3.0,
	    },
	    2);
	ui_row(row);
	ui_text_input(&box_asset_details_input, tr("Tag"), UI_ALIGN_LEFT, true, false);
	if (ui_icon_button(tr("Add"), ICON_PLUS, UI_ALIGN_CENTER) || g_ui->is_return_down) {
		if (!string_equals(box_asset_details_input, "")) {
			box_asset_details_set_tag(box_asset_details_input, true);
			box_asset_details_input = "";
		}
	}
}

static i32 box_asset_details_height() {
	i32 mh = 320;
	if (box_asset_details_has_name()) {
		mh = 360;
	}
	i32 tags = box_asset_details_tag_count();
	f32 row  = (UI_ELEMENT_H() + UI_ELEMENT_OFFSET()) / (f32)UI_SCALE();
	if (tags > 2) {
		mh += math_ceil((tags - 2) * row);
	}
	if (box_asset_details_multi() && !box_asset_details_has_name()) {
		mh += math_ceil(row);
	}
	i32 max = math_floor(iron_window_height() / (f32)UI_SCALE()) - 20;
	return mh < max ? mh : max;
}

static void box_asset_details_draw_count() {
	any_map_t *vars = any_map_create();
	any_map_set(vars, "count", string_tmp("%d", box_asset_details_count()));
	ui_text(vtr("{count} items", vars), UI_ALIGN_LEFT, 0x00000000);
	map_free(vars);
}

static void box_asset_details_box_draw() {
	box_asset_details_refresh();
	if (box_asset_details_count() == 0) {
		ui_box_hide();
		return;
	}
	ui_box_modalh = box_asset_details_height();
	if (box_asset_details_multi()) {
		box_asset_details_draw_count();
	}
	else if (box_asset_details_has_name()) {
		box_asset_details_draw_name();
	}
	box_asset_details_draw_tags();
	ui_end_element();
	if (ui_icon_button(tr("OK"), ICON_CHECK, UI_ALIGN_CENTER)) {
		ui_box_hide();
	}
}

static void box_asset_details_on_hide() {
	// A field left in edit mode keeps is_typing set, which blocks the undo and redo shortcuts
	if (g_ui->text_selected_id != 0) {
		ui_deselect_text(g_ui);
		g_ui->submit_text_id    = 0;
		g_ui->text_to_submit[0] = '\0';
	}
}

void box_asset_details_show(meta_category_t category, i32 index) {
	void *item = meta_item(category, index);
	if (item == NULL) {
		return;
	}
	any_array_t *selected = asset_selection_contains(category, item) ? asset_selection_get_tray_order(category) : NULL;
	any_array_t *items    = any_array_create(0);
	for (i32 i = 0; selected != NULL && i < selected->length; ++i) {
		if (category != META_CATEGORY_FONT || meta_item_index(category, selected->buffer[i]) > 0) { // The built-in font is not saved
			any_array_push(items, selected->buffer[i]);
		}
	}
	array_delete(selected);
	if (items->length == 0) {
		any_array_push(items, item);
	}
	array_delete(box_asset_details_items);
	box_asset_details_items = items;
	array_delete(box_asset_details_hints);
	box_asset_details_hints = i32_array_create(0);
	for (i32 i = 0; i < items->length; ++i) {
		i32_array_push(box_asset_details_hints, -1);
	}
	box_asset_details_tag_valid = false;
	box_asset_details_category  = category;
	box_asset_details_input     = "";
	box_asset_details_name      = "";
	ui_box_show_custom(&box_asset_details_box_draw, 400, box_asset_details_height(), &box_asset_details_on_hide, true, tr("Details"));
}
