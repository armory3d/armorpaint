
#include "../global.h"

void import_font_run_on_next_frame(slot_font_t_array_t *font_slots) {
	for (i32 i = 0; i < font_slots->length; ++i) {
		slot_font_t *f  = font_slots->buffer[i];
		g_context->font = f;
		any_array_push(g_project->_->fonts, f);
		util_render_make_font_preview();
	}
}

// The fonts reach the project on the next frame, so the caller cannot set the metadata after the import
void import_font_run_meta(char *path, meta_t *meta) {
	for (i32 i = 0; i < g_project->_->fonts->length; ++i) {
		slot_font_t *f = g_project->_->fonts->buffer[i];
		if (string_equals(f->file, path)) {
			console_info(strings_asset_already_imported());
			meta_free(meta);
			return;
		}
	}

	draw_font_t *font = data_get_font(path);
	draw_font_init(font); // Make sure font_ is ready
	i32                  count      = draw_font_count(font);
	slot_font_t_array_t *font_slots = any_array_create_from_raw((void *[]){}, 0);

	for (i32 i = 0; i < count; ++i) {
		string_array_t *ar   = string_split(path, PATH_SEP);
		char           *name = ar->buffer[ar->length - 1];
		draw_font_t    *f    = calloc(1, sizeof(draw_font_t));
		f->buf               = font->buf;
		f->index             = font->index;
		draw_font_init(f);
		if (!draw_set_font(f, util_render_font_preview_size)) {
			console_error(tr("Error: Failed to read font data"));
			continue;
		}

		slot_font_t *font_slot = slot_font_create(name, f, path);
		if (font_slots->length == 0) { // One entry per file: the first face of a collection gets it
			font_slot->meta = meta;
		}
		any_array_push(font_slots, font_slot);
	}
	if (font_slots->length == 0) {
		meta_free(meta);
	}

	sys_notify_on_next_frame(&import_font_run_on_next_frame, font_slots);

	ui_dock_redraw(TAB_AREA_STATUS);
}

void import_font_run(char *path) {
	import_font_run_meta(path, NULL);
}
