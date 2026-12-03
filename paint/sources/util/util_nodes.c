
#include "../global.h"

void ui_nodes_get_linked_nodes(ui_node_t_array_t *linked_nodes, ui_node_t *n, ui_node_canvas_t *c) {
	if (array_index_of(linked_nodes, n) == -1 && (n->flags & UI_NODE_FLAG_PREVIEW)) {
		any_array_push(linked_nodes, n);
	}
	for (i32 i = 0; i < c->links->length; ++i) {
		ui_node_link_t *l = c->links->buffer[i];
		if (l->from_id == n->id) {
			ui_node_t *nn = ui_get_node(c->nodes, l->to_id);
			if (nn != NULL) {
				ui_nodes_get_linked_nodes(linked_nodes, nn, c);
			}
		}
	}
}

node_group_t_array_t *ui_nodes_groups() {
	return ui_nodes_canvas_type == CANVAS_TYPE_MESH ? g_project->_->mesh_groups : g_project->_->material_groups;
}

node_group_t *ui_nodes_find_group(char *group_name) {
	return ui_nodes_canvas_type == CANVAS_TYPE_MESH ? nodes_mesh_get_group(group_name) : project_get_material_group_by_name(group_name);
}

bool ui_nodes_group_in_use(node_group_t *group) {
	return ui_nodes_canvas_type == CANVAS_TYPE_MESH ? nodes_mesh_group_in_use(group) : project_is_material_group_in_use(group);
}

bool ui_nodes_contains_node_group_recursive(node_group_t *group, char *group_name) {
	if (group == NULL) {
		return false;
	}
	if (string_equals(group->canvas->name, group_name)) {
		return true;
	}
	for (i32 i = 0; i < group->canvas->nodes->length; ++i) {
		ui_node_t *n = group->canvas->nodes->buffer[i];
		if (string_equals(n->type, "GROUP")) {
			node_group_t *g = ui_nodes_find_group(n->name);
			if (g != NULL && ui_nodes_contains_node_group_recursive(g, group_name)) {
				return true;
			}
		}
	}
	return false;
}

bool ui_nodes_can_place_group(char *group_name) {
	// Prevent Recursive node groups
	// The group to place must not contain the current group or a group that contains the current group
	if (ui_nodes_group_stack->length > 0) {
		for (i32 i = 0; i < ui_nodes_group_stack->length; ++i) {
			node_group_t *g = ui_nodes_group_stack->buffer[i];
			if (ui_nodes_contains_node_group_recursive(ui_nodes_find_group(group_name), g->canvas->name))
				return false;
		}
	}
	// Group was deleted / renamed
	return ui_nodes_find_group(group_name) != NULL;
}

static ui_node_t_array_t *ui_nodes_group_parents() {
	ui_node_t_array_t *parents = any_array_create_from_raw((void *[]){}, 0);
	ui_node_canvas_t  *outer   = ui_nodes_get_canvas(false);
	for (i32 i = 0; i < ui_nodes_group_stack->length; ++i) {
		char      *gname      = ui_nodes_group_stack->buffer[i]->canvas->name;
		ui_node_t *group_node = NULL;
		for (i32 j = 0; j < outer->nodes->length; ++j) {
			ui_node_t *n = outer->nodes->buffer[j];
			if (string_equals(n->type, "GROUP") && string_equals(n->name, gname)) {
				group_node = n;
				break;
			}
		}
		if (group_node != NULL) {
			any_array_push(parents, group_node);
		}
		outer = ui_nodes_group_stack->buffer[i]->canvas;
	}
	return parents;
}

gpu_texture_t *ui_nodes_get_node_preview_image(ui_node_t *n) {
	if (n == NULL) {
		return NULL;
	}
	gpu_texture_t *img = NULL;
	if (string_equals(n->type, "LAYER") || string_equals(n->type, "LAYER_MASK")) {
		i32 id = n->buttons->buffer[0]->default_value->buffer[0];
		if (id < g_project->_->layers->length) {
			img = g_project->_->layers->buffer[id]->texpaint;
		}
	}
	else if (string_equals(n->type, "MATERIAL")) {
		i32 id = n->buttons->buffer[0]->default_value->buffer[0];
		if (id < g_project->_->materials->length) {
			img = g_project->_->materials->buffer[id]->image;
		}
	}
	else if (string_equals(n->type, "OUTPUT_MATERIAL_PBR")) {
		img = g_context->material->image;
	}
	else if (string_equals(n->type, "brush_output_node")) {
		img = g_context->brush->image;
	}
	else if (string_equals(n->type, "TEX_IMAGE") &&
	         (n->inputs->length == 0 || ui_nodes_canvas_type == CANVAS_TYPE_MESH || parser_material_get_input_link(n->inputs->buffer[0]) == NULL)) {
		i32 i = n->buttons->buffer[0]->default_value->buffer[0];
		if (i >= 0 && i < g_project->_->assets->length) { // 9999 - Texture deleted
			img = project_get_image(g_project->_->assets->buffer[i]);
		}
	}
	else if (string_equals(n->type, "TEX_BAKE")) {
		char            *rt_name = string("bake_texture_node_%d", n->id);
		render_target_t *rt      = any_map_get(render_path_render_targets, rt_name);
		if (rt != NULL) {
			img = rt->_image;
		}
	}
	else if (string_equals(n->type, "TEX_SKY") && ui_nodes_canvas_type == CANVAS_TYPE_MATERIAL) {
		i32 socket = i32_imap_get(g_context->node_preview_socket_map, n->id);
		if (socket <= 0 && nodes_mesh_link(ui_nodes_get_canvas(true), n, 0) == NULL) {
			ui_node_t_array_t *parents = ui_nodes_group_parents();
			img                        = sky_texture_node_preview_image(n, parents);
			array_free(parents);
			free(parents);
		}
		else {
			img = any_imap_get(g_context->node_preview_map, n->id);
		}
	}
	else if (starts_with(n->type, "NEURAL_") && n->outputs->length > 0) {
		i32 socket = i32_imap_get(g_context->node_preview_socket_map, n->id);
		if (socket < 0 || socket >= n->outputs->length) {
			socket = 0;
		}
		img = any_imap_get(neural_node_results, n->outputs->buffer[socket]->id);
	}
	else if (ui_nodes_canvas_type == CANVAS_TYPE_MATERIAL) {
		img = any_imap_get(g_context->node_preview_map, n->id);
	}
	return img;
}

bool ui_nodes_has_group(ui_node_canvas_t *c) {
	for (i32 i = 0; i < c->nodes->length; ++i) {
		ui_node_t *n = c->nodes->buffer[i];
		if (string_equals(n->type, "GROUP")) {
			return true;
		}
	}
	return false;
}

ui_node_canvas_t *ui_nodes_get_group(ui_node_canvas_t_array_t *canvases, char *name) {
	for (i32 i = 0; i < canvases->length; ++i) {
		ui_node_canvas_t *c = canvases->buffer[i];
		if (string_equals(c->name, name)) {
			return c;
		}
	}
	return NULL;
}

void ui_nodes_traverse_group(ui_node_canvas_t_array_t *mgroups, ui_node_canvas_t *c) {
	for (i32 i = 0; i < c->nodes->length; ++i) {
		ui_node_t *n = c->nodes->buffer[i];
		if (string_equals(n->type, "GROUP")) {
			if (ui_nodes_get_group(mgroups, n->name) == NULL) {
				ui_node_canvas_t_array_t *canvases = any_array_create_from_raw((void *[]){}, 0);
				for (i32 i = 0; i < g_project->_->material_groups->length; ++i) {
					node_group_t *g = g_project->_->material_groups->buffer[i];
					any_array_push(canvases, g->canvas);
				}
				ui_node_canvas_t *group = ui_nodes_get_group(canvases, n->name);
				any_array_push(mgroups, util_clone_canvas(group));
				ui_nodes_traverse_group(mgroups, group);
			}
		}
	}
}

i32 ui_nodes_get_node_x() {
	return math_floor((mouse_x - ui_nodes_wx - UI_NODES_PAN_X()) / (float)UI_NODES_SCALE());
}

i32 ui_nodes_get_node_y() {
	return math_floor((mouse_y - ui_nodes_wy - UI_NODES_PAN_Y()) / (float)UI_NODES_SCALE());
}

node_list_t_array_t *ui_nodes_get_node_list() {
	return ui_nodes_canvas_type == CANVAS_TYPE_MATERIAL ? nodes_material_list : ui_nodes_canvas_type == CANVAS_TYPE_MESH ? nodes_mesh_list : nodes_brush_list;
}

string_array_t *ui_nodes_get_categories() {
	return ui_nodes_canvas_type == CANVAS_TYPE_MATERIAL ? nodes_material_categories
	       : ui_nodes_canvas_type == CANVAS_TYPE_MESH   ? nodes_mesh_categories
	                                                    : nodes_brush_categories;
}

ui_node_canvas_t *ui_nodes_get_canvas(bool groups) {
	if (ui_nodes_canvas_type == CANVAS_TYPE_MESH) {
		if (groups && ui_nodes_group_stack->length > 0) {
			return ui_nodes_group_stack->buffer[ui_nodes_group_stack->length - 1]->canvas;
		}
		return nodes_mesh_get(g_context->paint_object, true)->canvas;
	}
	if (ui_nodes_canvas_type == CANVAS_TYPE_MATERIAL) {
		if (groups && ui_nodes_group_stack->length > 0) {
			return ui_nodes_group_stack->buffer[ui_nodes_group_stack->length - 1]->canvas;
		}
		else {
			return g_context->material->canvas;
		}
	}
	else {
		return g_context->brush->canvas;
	}
}

ui_nodes_t *ui_nodes_get_nodes() {
	if (ui_nodes_canvas_type == CANVAS_TYPE_MESH) {
		if (ui_nodes_group_stack->length > 0) {
			return ui_nodes_group_stack->buffer[ui_nodes_group_stack->length - 1]->nodes;
		}
		return nodes_mesh_get(g_context->paint_object, true)->nodes;
	}
	if (ui_nodes_canvas_type == CANVAS_TYPE_MATERIAL) {
		if (ui_nodes_group_stack->length > 0) {
			return ui_nodes_group_stack->buffer[ui_nodes_group_stack->length - 1]->nodes;
		}
		else {
			return g_context->material->nodes;
		}
	}
	else {
		return g_context->brush->nodes;
	}
}

void ui_nodes_canvas_changed() {
	ui_nodes_recompile_mat       = true;
	ui_nodes_recompile_mat_final = true;
}

void ui_nodes_push_undo(ui_node_canvas_t *last_canvas) {
	if (last_canvas == NULL) {
		last_canvas = ui_nodes_get_canvas(true);
	}
	i32 canvas_group = -1;
	if (ui_nodes_canvas_type != CANVAS_TYPE_BRUSH && ui_nodes_group_stack->length > 0) {
		canvas_group = array_index_of(ui_nodes_groups(), ui_nodes_group_stack->buffer[ui_nodes_group_stack->length - 1]);
	}
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
	history_edit_nodes(last_canvas, ui_nodes_canvas_type, canvas_group);
}

void ui_viewnodes_on_node_remove(ui_node_t *n) {
	gpu_texture_t *img = any_imap_get(g_context->node_preview_map, n->id);
	if (img != NULL) {
		gpu_delete_texture(img);
		imap_delete(g_context->node_preview_map, n->id);
	}
}

void ui_viewnodes_on_node_changed(ui_node_t *n) {
	ui_nodes_node_changed = n;
}

void ui_nodes_capture_output() {
	ui_nodes_t       *ui_nodes = ui_nodes_get_nodes();
	ui_node_canvas_t *c        = ui_nodes_get_canvas(true);
	ui_node_t        *sel      = ui_get_node(c->nodes, ui_nodes->nodes_selected_id->buffer[0]);
	util_texture_capture_output(ui_nodes_get_node_preview_image(sel), "node_preview");
}

void ui_viewnodes_on_canvas_capture_output(void *_) {
	ui_nodes_capture_output();
}

void ui_viewnodes_on_canvas_released_duplicate(void *_) {
	ui_nodes_hwnd->redraws   = 2;
	ui_is_copy               = true;
	ui_is_paste              = true;
	ui_nodes_is_node_menu_op = true;
}

void ui_viewnodes_on_canvas_delete_on_next_frame(void *_) {
	ui_nodes_hwnd->redraws   = 2;
	g_ui->is_delete_down     = true;
	ui_nodes_is_node_menu_op = true;
}

void ui_viewnodes_on_canvas_delete(void *_) {
	sys_notify_on_end_frame(&ui_viewnodes_on_canvas_delete_on_next_frame, NULL);
}

void ui_viewnodes_on_canvas_paste(void *_) {
	ui_nodes_hwnd->redraws   = 2;
	ui_is_paste              = true;
	ui_nodes_is_node_menu_op = true;
}

void ui_viewnodes_on_canvas_copy(void *_) {
	ui_is_copy               = true;
	ui_nodes_is_node_menu_op = true;
}

void ui_viewnodes_on_canvas_cut(void *_) {
	ui_nodes_hwnd->redraws   = 2;
	ui_is_copy               = true;
	ui_is_cut                = true;
	ui_nodes_is_node_menu_op = true;
}

void ui_nodes_recompile() {
	nodes_mesh_refresh();

	if (ui_nodes_canvas_type == CANVAS_TYPE_MESH) {
		// Meshes are rebuilt once the change is done
		if (ui_nodes_recompile_mat_final) {
			if (ui_nodes_group_stack->length > 0) {
				nodes_mesh_update_all();
			}
			else {
				nodes_mesh_update(g_context->paint_object, false);
			}
		}
		ui_nodes_recompile_mat       = false;
		ui_nodes_recompile_mat_final = false;
		return;
	}

	if (ui_nodes_recompile_mat) {
		if (ui_nodes_canvas_type == CANVAS_TYPE_BRUSH) {
			make_material_parse_brush();
			util_render_make_brush_preview();
			if (slot_layer_is_path(g_context->layer)) {
				util_layer_repaint_path(g_context->layer);
			}
			ui_dock_redraw(TAB_AREA_SIDEBAR1);
		}
		else {
			if (layers_is_fill_material()) {
				if (!ui_nodes_recompile_mat_final) {
					layers_update_fill_layers_live();
				}
			}
			else if (layers_is_path_material()) {
				layers_update_path_layers();
			}
			else {
				util_render_make_material_preview();
			}

			if (ui_view2d_show && ui_view2d_type == VIEW_2D_TYPE_NODE) {
				ui_view2d_hwnd->redraws = 2;
			}
		}

		ui_dock_redraw(TAB_AREA_SIDEBAR1);
		if (g_context->split_view) {
			g_context->ddirty = 2;
		}

		ui_nodes_recompile_mat = false;
	}
	else if (ui_nodes_recompile_mat_final) {
		make_material_parse_paint_material(true);

		if (ui_nodes_canvas_type == CANVAS_TYPE_MATERIAL) {
			if (layers_is_fill_material()) {
				layers_update_fill_layers_keep_paint();
				util_render_make_material_preview();
			}
			if (layers_is_path_material()) {
				layers_update_path_layers();
				util_render_make_material_preview();
			}
			tab_meshes_refresh_overrides(g_context->material);
		}

		bool decal = context_is_decal();
		if (decal) {
			util_render_make_decal_preview();
		}

		ui_dock_redraw(TAB_AREA_SIDEBAR0);
		ui_nodes_recompile_mat_final = false;
	}
}

ui_node_t *ui_nodes_make_group_node(ui_node_canvas_t *group_canvas, ui_nodes_t *nodes, ui_node_canvas_t *canvas) {
	ui_node_t *def = ui_nodes_canvas_type == CANVAS_TYPE_MESH ? nodes_mesh_group_def : nodes_material_group->buffer[0];
	return ui_nodes_make_group_node_from(def, group_canvas, nodes, canvas);
}

ui_node_t *ui_nodes_make_group_node_from(ui_node_t *def, ui_node_canvas_t *group_canvas, ui_nodes_t *nodes, ui_node_canvas_t *canvas) {
	ui_node_t *node         = util_clone_canvas_node(def);
	node->name              = string_copy(group_canvas->name);
	node->id                = ui_next_node_id(canvas->nodes);
	node->x                 = ui_nodes_get_node_x();
	node->y                 = ui_nodes_get_node_y();
	ui_node_t *group_input  = NULL;
	ui_node_t *group_output = NULL;
	for (i32 i = 0; i < group_canvas->nodes->length; ++i) {
		ui_node_t *n = group_canvas->nodes->buffer[i];
		if (string_equals(n->type, "GROUP_INPUT")) {
			group_input = n;
		}
		else if (string_equals(n->type, "GROUP_OUTPUT")) {
			group_output = n;
		}
	}
	if (group_input != NULL && group_output != NULL) {
		for (i32 i = 0; i < group_input->outputs->length; ++i) {
			ui_node_socket_t *soc = group_input->outputs->buffer[i];
			ui_node_socket_t *s =
			    nodes_material_create_socket(nodes, node, soc->name, soc->type, canvas, soc->min, soc->max, f32_array_create_from_array(soc->default_value));
			s->color   = soc->color;
			s->display = soc->display;
			any_array_push(node->inputs, s);
		}
		for (i32 i = 0; i < group_output->inputs->length; ++i) {
			ui_node_socket_t *soc = group_output->inputs->buffer[i];
			ui_node_socket_t *s =
			    nodes_material_create_socket(nodes, node, soc->name, soc->type, canvas, soc->min, soc->max, f32_array_create_from_array(soc->default_value));
			s->color   = soc->color;
			s->display = soc->display;
			any_array_push(node->outputs, s);
		}
	}
	return node;
}

void ui_nodes_make_node_preview(ui_node_t *node) {
	g_context->node_preview_name = string_copy(node->name);

	if (string_equals(node->type, "LAYER") || string_equals(node->type, "LAYER_MASK") || string_equals(node->type, "MATERIAL") ||
	    string_equals(node->type, "OUTPUT_MATERIAL_PBR")) {
		return;
	}

	if (ui_nodes_canvas_type != CANVAS_TYPE_MATERIAL) {
		return;
	}

	ui_node_canvas_t  *current_canvas = ui_nodes_get_canvas(true);
	ui_node_t_array_t *nodes          = current_canvas->nodes;
	if (array_index_of(nodes, node) == -1) {
		return;
	}

	ui_node_canvas_t  *group_canvas  = ui_nodes_group_stack->length > 0 ? ui_nodes_group_stack->buffer[ui_nodes_group_stack->length - 1]->canvas : NULL;
	ui_node_t_array_t *group_parents = ui_nodes_group_parents();

	if (string_equals(node->type, "TEX_SKY")) {
		gpu_texture_t *current = _draw_current;
		bool           in_use  = gpu_in_use;
		if (in_use) {
			draw_end();
		}
		char *id = make_material_node_preview_id(node, group_parents);
		sky_texture_node_bake(node, group_canvas, group_parents, id);
		if (in_use) {
			draw_begin(current, false, 0);
		}
		ui_nodes_hwnd->redraws  = 2;
		ui_view2d_hwnd->redraws = 2;
		i32 socket              = i32_imap_get(g_context->node_preview_socket_map, node->id);
		if (socket <= 0 && nodes_mesh_link(current_canvas, node, 0) == NULL) {
			array_free(group_parents);
			free(group_parents);
			return;
		}
	}

	i32            pw  = string_equals(node->type, "TEX_SKY") ? config_get_texture_res_x() : util_render_node_preview_size;
	i32            ph  = string_equals(node->type, "TEX_SKY") ? math_max(config_get_texture_res_y() / 2, 1) : util_render_node_preview_size;
	gpu_texture_t *img = any_imap_get(g_context->node_preview_map, node->id);
	if (img == NULL || img->width != pw || img->height != ph) {
		if (img != NULL) {
			gpu_delete_texture(img);
		}
		img = gpu_create_render_target(pw, ph, GPU_TEXTURE_FORMAT_RGBA32);
		any_imap_set(g_context->node_preview_map, node->id, img);
	}

	ui_nodes_hwnd->redraws = 2;
	util_render_make_node_preview(current_canvas, node, img, group_canvas, group_canvas != NULL ? group_parents : NULL);
	array_free(group_parents);
	free(group_parents);
}

ui_node_t *ui_nodes_make_node(ui_node_t *n, ui_nodes_t *nodes, ui_node_canvas_t *canvas) {
	ui_node_t *node = calloc(1, sizeof(ui_node_t));
	node->id        = ui_next_node_id(canvas->nodes);
	node->name      = string_copy(n->name);
	node->type      = string_copy(n->type);
	node->x         = ui_nodes_get_node_x();
	node->y         = ui_nodes_get_node_y();
	node->color     = n->color;
	node->inputs    = any_array_create_from_raw((void *[]){}, 0);
	node->outputs   = any_array_create_from_raw((void *[]){}, 0);
	node->buttons   = any_array_create_from_raw((void *[]){}, 0);
	node->width     = n->width;
	node->flags     = g_config->node_previews ? UI_NODE_FLAG_PREVIEW : UI_NODE_FLAG_NONE;
	i32 count       = 0;
	for (i32 i = 0; i < n->inputs->length; ++i) {
		ui_node_socket_t *soc = calloc(1, sizeof(ui_node_socket_t));
		soc->id               = ui_get_socket_id(canvas->nodes) + count;
		count++;
		soc->node_id       = node->id;
		soc->name          = string_copy(n->inputs->buffer[i]->name);
		soc->type          = string_copy(n->inputs->buffer[i]->type);
		soc->color         = n->inputs->buffer[i]->color;
		soc->default_value = f32_array_create_from_array(n->inputs->buffer[i]->default_value);
		soc->min           = n->inputs->buffer[i]->min;
		soc->max           = n->inputs->buffer[i]->max;
		soc->precision     = n->inputs->buffer[i]->precision;
		soc->display       = n->inputs->buffer[i]->display;
		any_array_push(node->inputs, soc);
	}
	for (i32 i = 0; i < n->outputs->length; ++i) {
		ui_node_socket_t *soc = calloc(1, sizeof(ui_node_socket_t));
		soc->id               = ui_get_socket_id(canvas->nodes) + count;
		count++;
		soc->node_id       = node->id;
		soc->name          = string_copy(n->outputs->buffer[i]->name);
		soc->type          = string_copy(n->outputs->buffer[i]->type);
		soc->color         = n->outputs->buffer[i]->color;
		soc->default_value = f32_array_create_from_array(n->outputs->buffer[i]->default_value);
		soc->min           = n->outputs->buffer[i]->min;
		soc->max           = n->outputs->buffer[i]->max;
		soc->precision     = n->outputs->buffer[i]->precision;
		soc->display       = n->outputs->buffer[i]->display;
		any_array_push(node->outputs, soc);
	}
	for (i32 i = 0; i < n->buttons->length; ++i) {
		ui_node_button_t *but = calloc(1, sizeof(ui_node_button_t));
		but->name             = string_copy(n->buttons->buffer[i]->name);
		but->type             = string_copy(n->buttons->buffer[i]->type);
		but->output           = n->buttons->buffer[i]->output;
		but->default_value    = f32_array_create_from_array(n->buttons->buffer[i]->default_value);
		if (n->buttons->buffer[i]->data != NULL) {
			but->data = u8_array_create_from_array(n->buttons->buffer[i]->data);
		}
		but->min       = n->buttons->buffer[i]->min;
		but->max       = n->buttons->buffer[i]->max;
		but->precision = n->buttons->buffer[i]->precision;
		but->height    = n->buttons->buffer[i]->height;
		any_array_push(node->buttons, but);
	}
	ui_nodes_node_changed = node;
	return node;
}
