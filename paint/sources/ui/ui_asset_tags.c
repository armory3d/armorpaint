
#include "../global.h"

static char *ui_asset_tags_selected[META_CATEGORY_COUNT];
static char *ui_asset_tags_selected_lower[META_CATEGORY_COUNT];

static void ui_asset_tags_select(meta_category_t category, char *tag) {
	char *prev                       = ui_asset_tags_selected[category];
	ui_asset_tags_selected[category] = tag != NULL ? string_copy(tag) : NULL;
	free(prev);
	free(ui_asset_tags_selected_lower[category]);
	ui_asset_tags_selected_lower[category] = tag != NULL ? string_copy(meta_lower_tmp(tag)) : NULL;
}

static bool ui_asset_tags_equals_lower(char *tag, char *lower) {
	for (; *tag != 0 && *lower != 0; ++tag, ++lower) {
		if ((char)tolower((unsigned char)*tag) != *lower) {
			return false;
		}
	}
	return *tag == *lower;
}

// Pointers and lengths only: a tag added, removed or replaced, or a meta set or freed changes it
u64 ui_asset_tags_hash(meta_t *m, u64 h) {
	h = (h ^ (u64)(uintptr_t)m) * 0x100000001b3ull;
	if (m != NULL && m->tags != NULL) {
		h = (h ^ (u64)(uintptr_t)m->tags) * 0x100000001b3ull;
		h = (h ^ (u64)m->tags->length) * 0x100000001b3ull;
		for (i32 j = 0; j < m->tags->length; ++j) {
			h = (h ^ (u64)(uintptr_t)m->tags->buffer[j]) * 0x100000001b3ull;
		}
	}
	return h;
}

static string_array_t *ui_asset_tags_cache[META_CATEGORY_COUNT];
static u64             ui_asset_tags_cache_hash[META_CATEGORY_COUNT];
static i32             ui_asset_tags_cache_frame[META_CATEGORY_COUNT];
static bool            ui_asset_tags_cache_valid[META_CATEGORY_COUNT];

static string_array_t *ui_asset_tags_in_use(meta_category_t category) {
	if (ui_asset_tags_cache_valid[category] && ui_asset_tags_cache_frame[category] == g_context->frame) {
		return ui_asset_tags_cache[category];
	}
	i32 count = meta_count(category);
	u64 hash  = 0xcbf29ce484222325ull ^ (u64)count;
	for (i32 i = 0; i < count; ++i) {
		hash = ui_asset_tags_hash(meta_peek(category, i), hash);
	}
	ui_asset_tags_cache_frame[category] = g_context->frame;
	if (ui_asset_tags_cache_valid[category] && ui_asset_tags_cache_hash[category] == hash) {
		return ui_asset_tags_cache[category];
	}

	string_array_t *tags = ui_asset_tags_cache[category];
	for (i32 i = 0; tags != NULL && i < tags->length; ++i) {
		free(tags->buffer[i]);
	}
	array_delete(tags);
	tags                  = string_array_create(0);
	string_array_t *lower = string_array_create(0);
	for (i32 i = 0; i < count; ++i) {
		meta_t *m = meta_peek(category, i);
		for (i32 j = 0; m != NULL && m->tags != NULL && j < m->tags->length; ++j) {
			char *l = meta_lower_tmp(m->tags->buffer[j]);
			if (string_array_index_of(lower, l) >= 0) {
				continue;
			}
			i32 pos = 0;
			while (pos < lower->length && strcmp(lower->buffer[pos], l) < 0) {
				pos++;
			}
			array_insert((any_array_t *)lower, pos, l);
			array_insert((any_array_t *)tags, pos, string_copy(m->tags->buffer[j]));
		}
	}
	array_delete(lower);
	ui_asset_tags_cache[category]       = tags;
	ui_asset_tags_cache_hash[category]  = hash;
	ui_asset_tags_cache_valid[category] = true;
	return tags;
}

static bool ui_asset_tags_any(meta_category_t category) {
	return ui_asset_tags_in_use(category)->length > 0;
}

f32_array_t *ui_asset_tags_tray_row(meta_category_t category, i32 buttons, f32 button_w, f32 search_w, bool clear_search) {
	bool         tags = ui_asset_tags_any(category);
	i32          n    = buttons + (search_w != 0 ? 1 : 0) + (tags ? 1 : 0) + (clear_search ? 1 : 0);
	f32_array_t *row  = f32_array_create_from_raw_tmp(NULL, n);
	i32          i    = 0;
	for (; i < buttons; ++i) {
		row->buffer[i] = button_w;
	}
	if (search_w != 0) {
		row->buffer[i++] = search_w;
	}
	if (tags) {
		row->buffer[i++] = -150;
	}
	if (clear_search) {
		row->buffer[i++] = -40;
	}
	return row;
}

void ui_asset_tags_filter(meta_category_t category) {
	string_array_t *tags = ui_asset_tags_in_use(category);
	char          **sel  = &ui_asset_tags_selected[category];
	i32             idx  = 0;
	if (*sel != NULL) { // The selected tag may be gone, fall back to All
		for (i32 i = 0; i < tags->length; ++i) {
			if (ui_asset_tags_equals_lower(tags->buffer[i], ui_asset_tags_selected_lower[category])) {
				idx = i + 1;
				break;
			}
		}
		if (idx == 0) {
			ui_asset_tags_select(category, NULL);
		}
	}
	if (tags->length == 0) {
		return;
	}
	string_array_t *texts = any_array_create_from_raw_tmp(NULL, tags->length + 1);
	texts->buffer[0]      = tr("All");
	for (i32 i = 0; i < tags->length; ++i) {
		texts->buffer[i + 1] = tags->buffer[i];
	}
	ui_combo(&idx, texts, tr("Tags"), false, UI_ALIGN_LEFT, true);
	if (ui_item_changed()) {
		ui_asset_tags_select(category, idx > 0 ? texts->buffer[idx] : NULL);
		asset_selection_clear();
	}
}

bool ui_asset_tags_active(meta_category_t category) {
	return ui_asset_tags_selected[category] != NULL;
}

bool ui_asset_tags_visible(meta_category_t category, i32 index) {
	char *sel = ui_asset_tags_selected_lower[category];
	if (sel == NULL) {
		return true;
	}
	meta_t *m = meta_peek(category, index);
	for (i32 i = 0; m != NULL && m->tags != NULL && i < m->tags->length; ++i) {
		if (ui_asset_tags_equals_lower(m->tags->buffer[i], sel)) {
			return true;
		}
	}
	return false;
}
