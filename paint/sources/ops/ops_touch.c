
#include "../global.h"

static char *ops_touch_action_paint_remap = "";

void ops_touch_update() {
	// Same mapping for paint and rotate (predefined in touch keymap)
	if (context_in_3d_view()) {
		char *paint_key  = any_map_get(g_keymap, "action_paint");
		char *rotate_key = any_map_get(g_keymap, "action_rotate");
		if (mouse_started("left") && string_equals(paint_key, rotate_key)) {
			ops_touch_action_paint_remap = string_copy(paint_key);
			ops_render_pick_pos_nor_tex();
			bool is_mesh = ops_render_picked_on_mesh();
#ifdef IRON_ANDROID
			// Allow rotating with both pen and touch, because hovering a pen prevents touch input on android
			bool pen_only = false;
#else
			bool pen_only = g_context->pen_painting_only;
#endif
			bool is_pen = pen_only && pen_down("tip");
			// Mesh picked or placing a shape - disable rotate
			// Pen painting only - rotate with touch, paint with pen
			if ((is_mesh && !pen_only) || is_pen || ops_shape_tool_takes_press() || ops_sculpt_tool_takes_press()) {
				any_map_set(g_keymap, "action_rotate", "");
				any_map_set(g_keymap, "action_paint", ops_touch_action_paint_remap);
			}
			// World sphere picked - disable paint
			else {
				any_map_set(g_keymap, "action_paint", "");
				any_map_set(g_keymap, "action_rotate", ops_touch_action_paint_remap);
			}
		}
		else if (!mouse_down("left") && !string_equals(ops_touch_action_paint_remap, "")) {
			any_map_set(g_keymap, "action_rotate", ops_touch_action_paint_remap);
			any_map_set(g_keymap, "action_paint", ops_touch_action_paint_remap);
			ops_touch_action_paint_remap = "";
		}
	}
}
