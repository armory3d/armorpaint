
#include "../global.h"

extern buffer_t *slot_material_default_canvas;

i32        _tab_meshes_draw_i;
i32        tab_meshes_mesh_name_edit = -1;
char      *tab_meshes_mesh_name_prev = NULL;
any_map_t *tab_meshes_preview_map    = NULL;
any_map_t *tab_meshes_override_map   = NULL; // object uid -> overridden material index

static i32 tab_meshes_material_drop_index = -1;

static i32_array_t *tab_meshes_collapsed    = NULL;
static i32_array_t *tab_meshes_selected     = NULL; // Uids of the multi-selected meshes, includes the paint object
static any_array_t *tab_meshes_pending_data = NULL;

static bool tab_meshes_is_collapsed(mesh_object_t *o) {
	return tab_meshes_collapsed != NULL && i32_array_index_of(tab_meshes_collapsed, o->base->uid) >= 0;
}

static void tab_meshes_set_collapsed(mesh_object_t *o, bool collapsed) {
	if (collapsed == tab_meshes_is_collapsed(o)) {
		return;
	}
	if (tab_meshes_collapsed == NULL) {
		tab_meshes_collapsed = i32_array_create(0);
	}
	collapsed ? i32_array_push(tab_meshes_collapsed, o->base->uid) : i32_array_remove(tab_meshes_collapsed, o->base->uid);
}

bool  tab_meshes_search_show  = false;
bool  tab_meshes_search_focus = false;
char *tab_meshes_search       = "";

static bool tab_meshes_slot_hidden(mesh_object_t *o) {
	object_t *p = o->base->parent;
	for (i32 i = 0; p != NULL && p != _scene_root && i < 4; ++i) {
		mesh_object_t *po = p->ext_type != NULL && string_equals(p->ext_type, "mesh_object_t") ? p->ext : NULL;
		if (po != NULL && tab_meshes_is_collapsed(po)) {
			return true;
		}
		p = p->parent;
	}

	stage_t *stage = tab_stages_get_stage();
	if (stage != NULL && string_array_index_of(stage->objects, o->base->name) < 0) {
		return true;
	}

	if (!tab_meshes_search_show || string_equals(tab_meshes_search, "")) {
		return false;
	}
	return string_index_of(to_lower_case(o->base->name), to_lower_case(tab_meshes_search)) < 0;
}

bool tab_meshes_is_selected(mesh_object_t *o) {
	return tab_meshes_selected != NULL && i32_array_index_of(tab_meshes_selected, o->base->uid) >= 0;
}

static void tab_meshes_clear_selected() {
	if (tab_meshes_selected != NULL) {
		tab_meshes_selected->length = 0;
	}
}

static mesh_object_t_array_t *tab_meshes_get_selected() {
	// Selected meshes in the slot order
	mesh_object_t_array_t *ar = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if (tab_meshes_is_selected(o)) {
			any_array_push(ar, o);
		}
	}
	return ar;
}

static void tab_meshes_validate_selected() {
	// Selection was changed elsewhere or the meshes are gone
	if (tab_meshes_selected == NULL || tab_meshes_selected->length == 0) {
		return;
	}
	mesh_object_t_array_t *selected = tab_meshes_get_selected();
	if (selected->length < 2 || selected->length != tab_meshes_selected->length || !tab_meshes_is_selected(g_context->paint_object)) {
		tab_meshes_clear_selected();
	}
	array_delete(selected);
}

static void tab_meshes_select_toggle(mesh_object_t *o) {
	// Ctrl + click
	if (tab_meshes_selected == NULL) {
		tab_meshes_selected = i32_array_create(0);
	}
	if (tab_meshes_selected->length == 0) {
		i32_array_push(tab_meshes_selected, g_context->paint_object->base->uid);
	}
	if (!tab_meshes_is_selected(o)) {
		i32_array_push(tab_meshes_selected, o->base->uid);
		return;
	}
	if (tab_meshes_selected->length < 2) {
		return;
	}
	i32_array_remove(tab_meshes_selected, o->base->uid);
	if (o == g_context->paint_object) {
		mesh_object_t_array_t *selected = tab_meshes_get_selected();
		g_context->paint_object         = selected->buffer[0];
		array_delete(selected);
	}
}

static void tab_meshes_select_range(i32 from, i32 to) {
	// Shift + click, ctrl + a
	if (tab_meshes_selected == NULL) {
		tab_meshes_selected = i32_array_create(0);
	}
	tab_meshes_selected->length = 0;
	context_deselected_uid      = -1;
	for (i32 i = from < to ? from : to; i <= (from < to ? to : from); ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if (!tab_meshes_slot_hidden(o) || o == g_context->paint_object) {
			i32_array_push(tab_meshes_selected, o->base->uid);
		}
	}
}

static void tab_meshes_set_selected(mesh_object_t_array_t *objects) {
	if (objects->length > 0) {
		tab_meshes_clear_selected();
		context_deselected_uid = -1;
		if (array_index_of(objects, g_context->paint_object) < 0) {
			g_context->paint_object = objects->buffer[0];
		}
		if (objects->length > 1) {
			if (tab_meshes_selected == NULL) {
				tab_meshes_selected = i32_array_create(0);
			}
			for (i32 i = 0; i < objects->length; ++i) {
				mesh_object_t *o = objects->buffer[i];
				i32_array_push(tab_meshes_selected, o->base->uid);
			}
		}
		ui_header_handle->redraws = 2;
		ui_dock_redraw(TAB_AREA_SIDEBAR0);
	}
	array_delete(objects);
}

// Selection made in the viewport, nothing is outlined when it is empty
void tab_meshes_select_objects(mesh_object_t_array_t *objects) {
	if (objects->length == 0) {
		tab_meshes_clear_selected();
		context_deselected_uid    = g_context->paint_object->base->uid;
		ui_header_handle->redraws = 2;
		ui_dock_redraw(TAB_AREA_SIDEBAR0);
	}
	tab_meshes_set_selected(objects);
}

// Shift + select in the viewport
void tab_meshes_add_objects(mesh_object_t_array_t *objects) {
	tab_meshes_validate_selected();
	bool                   multi = tab_meshes_selected != NULL && tab_meshes_selected->length > 0;
	mesh_object_t_array_t *ar    = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o        = g_project->_->paint_objects->buffer[i];
		bool           selected = multi ? tab_meshes_is_selected(o) : (o == g_context->paint_object && !context_object_deselected());
		if (selected || array_index_of(objects, o) >= 0) {
			any_array_push(ar, o);
		}
	}
	array_delete(objects);
	if (ar->length == 0) {
		array_delete(ar);
		return;
	}
	tab_meshes_set_selected(ar);
}

static void tab_meshes_select_visible(bool visible) {
	mesh_object_t_array_t *ar = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if (!tab_meshes_slot_hidden(o) && o->base->visible == visible) {
			any_array_push(ar, o);
		}
	}
	tab_meshes_set_selected(ar);
}

static void tab_meshes_select_invert() {
	bool                   multi = tab_meshes_selected != NULL && tab_meshes_selected->length > 0;
	mesh_object_t_array_t *ar    = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o        = g_project->_->paint_objects->buffer[i];
		bool           selected = multi ? tab_meshes_is_selected(o) : o == g_context->paint_object;
		if (!tab_meshes_slot_hidden(o) && !selected) {
			any_array_push(ar, o);
		}
	}
	tab_meshes_set_selected(ar);
}

static bool tab_meshes_has_children(mesh_object_t *o) {
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		if (g_project->_->paint_objects->buffer[i]->base->parent == o->base) {
			return true;
		}
	}
	return false;
}

static void tab_meshes_set_children_visible(object_t *parent, bool visible, bool *merge) {
	stage_t *stage = tab_stages_get_stage();
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *c = g_project->_->paint_objects->buffer[i];
		if (c->base->parent != parent) {
			continue;
		}
		c->base->visible = visible;
		if (stage != NULL) {
			tab_stages_set_hidden(stage, c->base->name, !visible);
		}
		if (tab_meshes_get_linked_override(c) < 0) {
			*merge = true;
		}
		tab_meshes_set_children_visible(c->base, visible, merge);
	}
}

void tab_meshes_toggle_visible(mesh_object_t *o) {
	bool visible = !o->base->visible;
	bool merge   = false;
	tab_meshes_set_children_visible(o->base, visible, &merge);
	o->base->visible = visible;
	tab_stages_apply_visible(o);
	if (merge && tab_meshes_get_linked_override(o) >= 0) {
		ops_mesh_visibility_changed();
	}
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
}

i32 tab_meshes_depth(mesh_object_t *o) {
	i32       depth = 0;
	object_t *p     = o->base->parent;
	while (p != NULL && p != _scene_root && depth < 4) {
		++depth;
		p = p->parent;
	}
	return depth;
}

static void tab_meshes_collect_children(mesh_object_t_array_t *objects, mesh_object_t **out, i32 *count, object_t *parent) {
	for (i32 i = 0; i < objects->length; ++i) {
		mesh_object_t *o = objects->buffer[i];
		object_t      *p = o->base->parent == _scene_root ? NULL : o->base->parent;
		if (p != parent) {
			continue;
		}
		out[(*count)++] = o;
		if (o->base->children->length > 0) {
			tab_meshes_collect_children(objects, out, count, o->base);
		}
	}
}

static i32 tab_meshes_remapped_mask(mesh_object_t **old_order, i32 length, i32 mask) {
	if (mask < 1 || mask > length) {
		return mask;
	}
	i32 index = array_index_of(g_project->_->paint_objects, old_order[mask - 1]);
	return index >= 0 ? index + 1 : mask;
}

static void tab_meshes_sort_hierarchy_from(mesh_object_t **old_order) {
	mesh_object_t_array_t *objects = g_project->_->paint_objects;
	i32                    length  = objects->length;
	mesh_object_t        **sorted  = calloc(length, sizeof(mesh_object_t *));
	i32                    count   = 0;
	tab_meshes_collect_children(objects, sorted, &count, NULL);

	// Meshes parented outside of the list
	for (i32 i = 0; i < length && count < length; ++i) {
		bool collected = false;
		for (i32 j = 0; j < count; ++j) {
			if (sorted[j] == objects->buffer[i]) {
				collected = true;
				break;
			}
		}
		if (!collected) {
			sorted[count++] = objects->buffer[i];
		}
	}

	memcpy(objects->buffer, sorted, length * sizeof(mesh_object_t *));
	free(sorted);

	bool changed = false;
	for (i32 i = 0; i < length; ++i) {
		if (old_order[i] != objects->buffer[i]) {
			changed = true;
			break;
		}
	}
	sculpt_sync_objects();
	if (!changed) {
		return;
	}

	if (g_project->_->layers != NULL) {
		for (i32 i = 0; i < g_project->_->layers->length; ++i) {
			slot_layer_t *l = g_project->_->layers->buffer[i];
			l->object_mask  = tab_meshes_remapped_mask(old_order, length, l->object_mask);
		}
	}
	g_context->layer_filter = tab_meshes_remapped_mask(old_order, length, g_context->layer_filter);
}

void tab_meshes_sort_hierarchy() {
	mesh_object_t_array_t *objects = g_project->_->paint_objects;
	if (objects == NULL || objects->length < 2) {
		sculpt_sync_objects();
		return;
	}
	mesh_object_t **old_order = malloc(objects->length * sizeof(mesh_object_t *));
	memcpy(old_order, objects->buffer, objects->length * sizeof(mesh_object_t *));
	tab_meshes_sort_hierarchy_from(old_order);
	free(old_order);
}

static int tab_meshes_sort_by_name_compare(const void *pa, const void *pb) {
	mesh_object_t *a = *(mesh_object_t **)pa;
	mesh_object_t *b = *(mesh_object_t **)pb;
	return strcmp(a->base->name, b->base->name);
}

void tab_meshes_sort_by_name() {
	mesh_object_t_array_t *objects = g_project->_->paint_objects;
	if (objects == NULL || objects->length < 2) {
		return;
	}
	mesh_object_t **old_order = malloc(objects->length * sizeof(mesh_object_t *));
	memcpy(old_order, objects->buffer, objects->length * sizeof(mesh_object_t *));
	// Siblings keep the sorted order when regrouped under parents
	array_sort((any_array_t *)objects, &tab_meshes_sort_by_name_compare);
	tab_meshes_sort_hierarchy_from(old_order);
	free(old_order);
	tab_timeline_sync();
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
}

void tab_meshes_set_drag_mesh(mesh_object_t *o, f32 off_x, f32 off_y) {
	base_drag_off_x      = off_x;
	base_drag_off_y      = off_y;
	base_drag_mesh       = o;
	g_context->drag_dest = array_index_of(g_project->_->paint_objects, o);
}

void tab_meshes_accept_mesh_drop(mesh_object_t *mesh) {
	i32 pos = array_index_of(g_project->_->paint_objects, mesh);
	if (pos == -1) {
		return;
	}
	i32 dest = g_context->drag_dest;
	if (dest == pos || dest == pos + 1) {
		return;
	}
	mesh_object_t_array_t *objects   = g_project->_->paint_objects;
	mesh_object_t        **old_order = malloc(objects->length * sizeof(mesh_object_t *));
	memcpy(old_order, objects->buffer, objects->length * sizeof(mesh_object_t *));
	array_remove(objects, mesh);
	i32 new_pos = dest > pos ? dest - 1 : dest;
	array_insert(objects, new_pos, mesh);
	tab_meshes_sort_hierarchy_from(old_order);
	free(old_order);
	tab_timeline_sync();
}

static void tab_meshes_delete_override_material(shader_data_t *md) {
	if (md == NULL || md->name == NULL || !starts_with(md->name, "_material_")) {
		return;
	}
	mesh_object_t_array_t *meshes = (mesh_object_t_array_t *)scene_meshes;
	for (i32 i = 0; i < meshes->length; ++i) {
		if (meshes->buffer[i]->material == md) {
			return; // Still in use
		}
	}
	for (i32 i = 0; i < md->contexts->length; ++i) {
		make_material_delete_context(md->contexts->buffer[i]);
	}
	array_free(md->contexts);
	free(md->contexts);
	free(md->name);
	free(md->_);
	free(md);
}

void tab_meshes_set_override_data(mesh_object_t *o, i32 mat_index, shader_data_t *data) {
	// Render an object with a chosen material instead of the painted layers
	if (tab_meshes_override_map == NULL) {
		tab_meshes_override_map = any_map_create();
	}
	shader_data_t *old     = o->material;
	char          *uid_key = i32_to_string(o->base->uid);
	if (mat_index < 0 || mat_index >= g_project->_->materials->length) {
		o->material = g_project->_->materials->buffer[0]->data;
		map_delete(tab_meshes_override_map, uid_key);
	}
	else {
		slot_material_t *slot = g_project->_->materials->buffer[mat_index];
		o->material           = data != NULL ? data : make_mesh_preview_viewport(slot);
		any_map_set(tab_meshes_override_map, string_copy(uid_key), string_copy(i32_to_string(mat_index)));
	}
	if (old != o->material) {
		tab_meshes_delete_override_material(old);
	}
}

void tab_meshes_set_override(mesh_object_t *o, i32 mat_index) {
	tab_meshes_set_override_data(o, mat_index, NULL);
}

void tab_meshes_reset_overrides() {
	shader_data_t *def = g_project->_->materials->buffer[0]->data;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o   = g_project->_->paint_objects->buffer[i];
		shader_data_t *old = o->material;
		o->material        = def;
		if (old != def) {
			tab_meshes_delete_override_material(old);
		}
	}

	if (tab_meshes_override_map == NULL) {
		return;
	}
	any_array_t *keys = map_keys(tab_meshes_override_map);
	for (i32 i = 0; i < keys->length; ++i) {
		free(any_map_get(tab_meshes_override_map, keys->buffer[i]));
		free(keys->buffer[i]);
	}
	array_free(keys);
	free(keys);
	map_free(tab_meshes_override_map);
	tab_meshes_override_map = NULL;
}

i32 tab_meshes_get_override(mesh_object_t *o) {
	if (tab_meshes_override_map == NULL) {
		return -1;
	}
	char *v = any_map_get(tab_meshes_override_map, i32_to_string(o->base->uid));
	return v != NULL ? parse_int(v) : -1;
}

i32 tab_meshes_get_linked_override(mesh_object_t *o) {
	i32 owner = ops_mesh_data_owner(o->data);
	return tab_meshes_get_override(owner >= 0 ? g_project->_->paint_objects->buffer[owner] : o);
}

void tab_meshes_set_linked_override(mesh_object_t *o, i32 mat_index) {
	bool was_paintable = tab_meshes_get_linked_override(o) < 0;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *p = g_project->_->paint_objects->buffer[i];
		if (p->data == o->data) {
			tab_meshes_set_override(p, mat_index);
		}
	}
	if (was_paintable != (tab_meshes_get_linked_override(o) < 0)) {
		ops_mesh_visibility_changed();
	}
}

void tab_meshes_accept_material_drop(slot_material_t *material) {
	i32 index                      = tab_meshes_material_drop_index;
	tab_meshes_material_drop_index = -1;
	if (index < 0 || index >= g_project->_->paint_objects->length) {
		return;
	}
	i32 mat_index = array_index_of(g_project->_->materials, material);
	if (mat_index < 0) {
		return;
	}
	mesh_object_t *o = g_project->_->paint_objects->buffer[index];
	if (tab_meshes_get_linked_override(o) == mat_index) {
		return;
	}
	tab_meshes_set_linked_override(o, mat_index);
	g_context->ddirty         = 2;
	g_context->rtdirty        = 2;
	g_project->mesh_materials = i32_array_create(0);
}

void tab_meshes_refresh_overrides(slot_material_t *material) {
	if (tab_meshes_override_map == NULL) {
		return;
	}
	i32 mat_index = array_index_of(g_project->_->materials, material);
	if (mat_index < 0) {
		return;
	}
	shader_data_t *data = NULL;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if (tab_meshes_get_override(o) != mat_index) {
			continue;
		}
		tab_meshes_set_override_data(o, mat_index, data);
		data = o->material;
	}
	if (data != NULL) {
		g_context->ddirty  = 2;
		g_context->rtdirty = 2;
	}
}

void tab_meshes_on_material_deleted(i32 deleted_index) {
	if (tab_meshes_override_map == NULL) {
		return;
	}
	bool changed = false;
	bool reset   = false;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o   = g_project->_->paint_objects->buffer[i];
		i32            idx = tab_meshes_get_override(o);
		if (idx < 0) {
			continue;
		}
		if (idx == deleted_index) {
			tab_meshes_set_override(o, -1); // Reset
			changed = true;
			reset   = true;
		}
		else if (idx > deleted_index) {
			tab_meshes_set_override(o, idx - 1); // Offset by deleted material
			changed = true;
		}
	}
	if (reset) {
		ops_mesh_visibility_changed(); // Paintable again
	}
	if (changed) {
		g_project->mesh_materials = i32_array_create(0);
		g_context->ddirty         = 2;
		g_context->rtdirty        = 2;
	}
}

void tab_meshes_on_material_reordered(i32 old_index, i32 new_index) {
	if (tab_meshes_override_map == NULL || old_index == new_index) {
		return;
	}
	bool changed = false;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o   = g_project->_->paint_objects->buffer[i];
		i32            idx = tab_meshes_get_override(o);
		if (idx < 0) {
			continue;
		}
		i32 new_idx = idx;
		if (idx == old_index) {
			new_idx = new_index;
		}
		else if (old_index < new_index && idx > old_index && idx <= new_index) {
			new_idx = idx - 1;
		}
		else if (old_index > new_index && idx >= new_index && idx < old_index) {
			new_idx = idx + 1;
		}
		if (new_idx != idx) {
			tab_meshes_set_override(o, new_idx);
			changed = true;
		}
	}
	if (changed) {
		g_project->mesh_materials = i32_array_create(0);
		g_context->ddirty         = 2;
		g_context->rtdirty        = 2;
	}
}

static i32 tab_meshes_delete_index = 0;

static mesh_object_t *tab_meshes_select_after_delete() {
	// Keep the selection on the same row
	mesh_object_t_array_t *objects = g_project->_->paint_objects;
	i32                    index   = tab_meshes_delete_index < objects->length ? tab_meshes_delete_index : objects->length - 1;
	if (index < 0) {
		index = 0;
	}
	for (i32 i = index; i < objects->length; ++i) {
		if (!tab_meshes_slot_hidden(objects->buffer[i])) {
			return objects->buffer[i];
		}
	}
	for (i32 i = index - 1; i >= 0; --i) {
		if (!tab_meshes_slot_hidden(objects->buffer[i])) {
			return objects->buffer[i];
		}
	}
	return context_main_object();
}

void tab_meshes_draw_context_menu_delete_next_frame(mesh_object_t *o) {
	ops_mesh_remove_merged();
	i32 pending = tab_meshes_pending_data != NULL ? array_index_of(tab_meshes_pending_data, o->data) : -1;
	if (pending >= 0) {
		array_splice(tab_meshes_pending_data, pending, 1);
		ops_mesh_delete_data_uncache(o->data);
	}
	mesh_object_remove(o);
	tab_stages_prune();
	g_context->paint_object = tab_meshes_select_after_delete();
	ops_mesh_merge(NULL);
	g_context->ddirty = 2;
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
}

static void tab_meshes_reparent_keep_world(object_t *child, object_t *parent) {
	mat4_t world = child->transform->world;
	object_set_parent(child, parent);
	mat4_t parent_world = child->parent != NULL ? child->parent->transform->world : mat4_identity();
	transform_set_matrix(child->transform, mat4_mult_mat(world, mat4_inv(parent_world)));
}

static bool tab_meshes_in_other_stage(stage_t *stage, char *name) {
	for (i32 i = 0; i < g_project->stages->length; ++i) {
		stage_t *s = g_project->stages->buffer[i];
		if (s != stage && string_array_index_of(s->objects, name) >= 0) {
			return true;
		}
	}
	return false;
}

void tab_meshes_draw_context_menu_delete(mesh_object_t *o) {
	char *mesh_name         = o->base->name;
	tab_meshes_delete_index = array_index_of(g_project->_->paint_objects, o);

	// Mesh is still used by another stage
	stage_t *stage = tab_stages_get_stage();
	if (stage != NULL && tab_meshes_in_other_stage(stage, mesh_name)) {
		i32 idx = string_array_index_of(stage->objects, mesh_name);
		if (idx >= 0) {
			array_splice(stage->objects, idx, 1);
		}
		tab_stages_set_hidden(stage, mesh_name, false);
		o->base->visible        = false;
		g_context->paint_object = tab_meshes_select_after_delete();
		ops_mesh_visibility_changed();
		ops_physics_apply_stage(stage);
		ui_header_handle->redraws = 2;
		ui_dock_redraw(TAB_AREA_SIDEBAR0);
		return;
	}

	array_remove(g_project->_->paint_objects, o);
	meta_object_set(o, NULL);
	tab_timeline_on_mesh_deleted(mesh_name);
	nodes_mesh_remove(o);

	// Last user of the data, freed on the next frame
	if (ops_mesh_data_owner(o->data) == -1 && !nodes_mesh_holds(o->data)) {
		if (tab_meshes_pending_data == NULL) {
			tab_meshes_pending_data = any_array_create(0);
		}
		any_array_push(tab_meshes_pending_data, o->data);
	}

	object_t *new_root = g_project->_->paint_objects->buffer[0]->base;
	if (new_root->parent == o->base) {
		tab_meshes_reparent_keep_world(new_root, NULL);
	}
	while (o->base->children->length > 0) {
		tab_meshes_reparent_keep_world(o->base->children->buffer[0], new_root);
	}
	tab_meshes_sort_hierarchy();

	sys_notify_on_next_frame(tab_meshes_draw_context_menu_delete_next_frame, o);
}

static char *f32_to_string2(float f) {
	return f32_to_string((int)(f * 100) / 100.0);
}

void tab_meshes_duplicate_next_frame(void *_) {
	ops_mesh_duplicate();
}

static void tab_meshes_delete_preview(mesh_object_t *o) {
	char          *uid_key = i32_to_string(o->base->uid);
	gpu_texture_t *preview = tab_meshes_preview_map != NULL ? any_map_get(tab_meshes_preview_map, uid_key) : NULL;
	if (preview != NULL) {
		gpu_delete_texture(preview);
		map_delete(tab_meshes_preview_map, uid_key);
	}
}

static bool tab_meshes_float_input(f32 *value, void *id, char *label) {
	char *text = f32_to_string2(*value);
	ui_set_next_id((ui_id_t)id);
	ui_text_input(&text, label, UI_ALIGN_LEFT, true, false);
	if (!ui_item_changed()) {
		return false;
	}
	*value = parse_float(text);
	return true;
}

static void tab_meshes_collider_moved(mesh_object_t *o) {
	if (o->base->_->body != NULL) {
		physics_body_sync_transform(o->base->_->body);
		sim_world_collider_moved();
	}
}

void tab_meshes_draw_transform_loc(mesh_object_t *o, char *ns) {
	transform_t *t        = o->base->transform;
	vec4_t       prev_loc = t->loc;

	ui_push_id((ui_id_t)ns);
	bool changed = tab_meshes_float_input(&t->loc.x, &t->loc.x, "X");
	changed |= tab_meshes_float_input(&t->loc.y, &t->loc.y, "Y");
	changed |= tab_meshes_float_input(&t->loc.z, &t->loc.z, "Z");
	ui_pop_id();

	if (changed) {
		history_object_transform(o, prev_loc, t->rot, t->scale);
		transform_build_matrix(t);
		transform_compute_dim(t);
		tab_meshes_collider_moved(o);
		ops_mesh_transform_changed();
		g_context->ddirty = 2;
	}
}

void tab_meshes_draw_transform_rot(mesh_object_t *o, char *ns) {
	transform_t *t   = o->base->transform;
	vec4_t       rot = quat_get_euler(t->rot);
	rot              = vec4_mult(rot, 180 / 3.141592);

	ui_push_id((ui_id_t)ns);
	bool changed = tab_meshes_float_input(&rot.x, &t->rot.x, "X");
	changed |= tab_meshes_float_input(&rot.y, &t->rot.y, "Y");
	changed |= tab_meshes_float_input(&rot.z, &t->rot.z, "Z");
	ui_pop_id();

	if (changed) {
		history_object_transform(o, t->loc, t->rot, t->scale);
		rot    = vec4_mult(rot, 3.141592 / 180.0);
		t->rot = quat_from_euler(rot.x, rot.y, rot.z);
		transform_build_matrix(t);
		transform_compute_dim(t);
		tab_meshes_collider_moved(o);
		ops_mesh_transform_changed();
		g_context->ddirty = 2;
	}
}

void tab_meshes_draw_transform_scale(mesh_object_t *o, char *ns) {
	transform_t *t          = o->base->transform;
	vec4_t       prev_scale = t->scale;

	ui_push_id((ui_id_t)ns);
	bool changed = tab_meshes_float_input(&t->scale.x, &t->scale.x, "X");
	changed |= tab_meshes_float_input(&t->scale.y, &t->scale.y, "Y");
	changed |= tab_meshes_float_input(&t->scale.z, &t->scale.z, "Z");
	ui_pop_id();

	if (changed) {
		history_object_transform(o, t->loc, t->rot, prev_scale);
		transform_build_matrix(t);
		transform_compute_dim(t);
		tab_meshes_collider_moved(o);
		ops_mesh_transform_changed();
		g_context->ddirty = 2;
	}
}

void tab_meshes_merge_selected_next_frame(void *_) {
	mesh_object_t_array_t *selected = tab_meshes_get_selected();
	tab_meshes_clear_selected();
	if (selected->length > 1) {
		for (i32 i = 0; i < selected->length; ++i) {
			tab_meshes_delete_preview(selected->buffer[i]);
		}
		ops_mesh_merge_geometry_objects(selected);
	}
	array_delete(selected);
}

void tab_meshes_delete_selected_next_frame(void *_) {
	// Multi-selected meshes or the paint object
	mesh_object_t_array_t *selected = tab_meshes_get_selected();
	if (selected->length == 0) {
		any_array_push(selected, g_context->paint_object);
	}
	tab_meshes_clear_selected();
	// At least one mesh has to remain, keep the first one
	i32 first = selected->length == g_project->_->paint_objects->length ? 1 : 0;
	for (i32 i = selected->length - 1; i >= first; --i) {
		tab_meshes_draw_context_menu_delete(selected->buffer[i]);
	}
	array_delete(selected);
}

static mesh_object_t_array_t *tab_meshes_menu_objects(mesh_object_t *o) {
	// Geometry actions apply to the mesh and its children, o is NULL for the multi-selected meshes
	if (o != NULL) {
		return ops_mesh_get_hierarchy(o);
	}
	mesh_object_t_array_t *ar = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *p = g_project->_->paint_objects->buffer[i];
		for (object_t *q = p->base; q != NULL && q != _scene_root; q = q->parent) {
			mesh_object_t *qo = q->ext_type != NULL && string_equals(q->ext_type, "mesh_object_t") ? q->ext : NULL;
			if (qo != NULL && tab_meshes_is_selected(qo)) {
				any_array_push(ar, p);
				break;
			}
		}
	}
	mesh_object_t_array_t *unique = ops_mesh_dedup_data(ar);
	array_delete(ar);
	return unique;
}

static bool tab_meshes_menu_delete() {
	if (g_project->_->paint_objects->length > 1 && ui_menu_button(tr("Delete"), "delete", ICON_DELETE)) {
		sys_notify_on_next_frame(tab_meshes_delete_selected_next_frame, NULL);
		return true;
	}
	return false;
}

static bool tab_meshes_menu_uv_unwrap(mesh_object_t *o) {
	if (ui_menu_button(tr("UV Unwrap"), "", ICON_NONE)) {
		project_unwrap_mesh_box(tab_meshes_menu_objects(o));
		return true;
	}
	return false;
}

static bool tab_meshes_menu_origin(mesh_object_t *o) {
	if (ui_menu_button(tr("Origin to Geometry"), "", ICON_NONE)) {
		ops_mesh_origin_to_geometry(tab_meshes_menu_objects(o));
		g_context->ddirty = 2;
		return true;
	}
	if (ui_menu_button(tr("Geometry to Origin"), "", ICON_NONE)) {
		ops_mesh_to_origin(tab_meshes_menu_objects(o));
		g_context->ddirty = 2;
		return true;
	}
	return false;
}

static mesh_object_t *tab_meshes_modifier_object = NULL;
static ui_node_t     *tab_meshes_modifier_node   = NULL;

static void tab_meshes_draw_modifier_menu() {
	// Values of a mesh node, applied to the mesh and its children
	ui_node_t *node = tab_meshes_modifier_node;
	ui_menu_label(tr(node->name), NULL);

	for (i32 i = 0; i < node->buttons->length; ++i) {
		ui_node_button_t *but = node->buttons->buffer[i];
		f32              *v   = but->default_value->buffer;
		if (string_equals(but->type, "BOOL")) {
			bool b = v[0] > 0;
			ui_check(&b, tr(but->name), "");
			v[0] = b ? 1 : 0;
		}
		else if (string_equals(but->type, "ENUM") && but->data != NULL && but->data->length > 1) {
			string_array_t *texts = string_split((char *)but->data->buffer, "\n");
			i32             value = (i32)v[0];
			ui_set_next_id((ui_id_t)but);
			ui_combo(&value, texts, tr(but->name), true, UI_ALIGN_LEFT, false);
			v[0] = value;
			string_split_free(texts);
		}
		else if (string_equals(but->type, "ENUM")) {
			// Items of the project, like layers
			string_array_t *texts = base_combo_enum_texts(node->type);
			if (texts != NULL) {
				i32 value = (i32)v[0];
				ui_set_next_id((ui_id_t)but);
				ui_combo(&value, texts, tr(but->name), true, UI_ALIGN_LEFT, false);
				v[0] = value;
			}
		}
	}

	for (i32 i = 0; i < node->inputs->length; ++i) {
		ui_node_socket_t *soc = node->inputs->buffer[i];
		f32              *v   = soc->default_value->buffer;
		if (string_equals(soc->type, "VECTOR")) {
			ui_row4();
			ui_text(tr(soc->name), UI_ALIGN_LEFT, 0x00000000);
			tab_meshes_float_input(&v[0], &v[0], "X");
			tab_meshes_float_input(&v[1], &v[1], "Y");
			tab_meshes_float_input(&v[2], &v[2], "Z");
		}
		else if (string_equals(soc->type, "VALUE")) {
			ui_slider(&v[0], tr(soc->name), soc->min, soc->max, true, soc->precision, true, UI_ALIGN_LEFT, true);
		}
	}

	bool changed = g_ui->changed || g_ui->is_typing;

	if (ui_menu_button(tr("Apply"), "", ICON_CHECK)) {
		mesh_object_t *o = tab_meshes_modifier_object;
		if (array_index_of(g_project->_->paint_objects, o) >= 0) {
			mesh_object_t_array_t *objects = ops_mesh_get_hierarchy(o);
			for (i32 i = 0; i < objects->length; ++i) {
				nodes_mesh_apply_modifier(objects->buffer[i]);
			}
			array_delete(objects);
		}
		return;
	}

	// Stays open while the values are edited
	i32 padding = ui_menu_padding();
	if (changed || (g_ui->input_x >= ui_menu_x && g_ui->input_x < ui_menu_x + g_ui->_w + padding * 2 && g_ui->input_y >= ui_menu_y &&
	                g_ui->input_y < ui_menu_y + ui_menu_h + padding * 2 && !g_ui->is_escape_down)) {
		ui_menu_keep_open = true;
	}
}

static void tab_meshes_menu_modifiers(mesh_object_t *o) {
	if (!ui_menu_sub_button(tr("Modifiers"))) {
		return;
	}
	// The modifiers of the mesh nodes
	nodes_mesh_init();
	i32 count = 0;
	for (i32 i = 0; i < nodes_mesh_modifier->length; ++i) {
		if (!string_equals(nodes_mesh_modifier->buffer[i]->type, "MESH_SCRIPT")) {
			count++;
		}
	}
	ui_menu_sub_begin(count);
	for (i32 i = 0; i < nodes_mesh_modifier->length; ++i) {
		ui_node_t *def = nodes_mesh_modifier->buffer[i];
		if (string_equals(def->type, "MESH_SCRIPT")) {
			continue;
		}
		if (ui_menu_button(tr(def->name), "", ICON_NONE)) {
			tab_meshes_modifier_object = o;
			tab_meshes_modifier_node   = nodes_mesh_modifier_node(def);
			ui_menu_draw(&tab_meshes_draw_modifier_menu, -1, -1);
		}
	}
	ui_menu_sub_end();
}

void tab_meshes_draw_context_menu_selected() {
	if (tab_meshes_menu_delete()) {
		return;
	}

	ui_menu_separator();

	if (ui_menu_button(tr("Merge Geometry"), "", ICON_NONE)) {
		sys_notify_on_next_frame(tab_meshes_merge_selected_next_frame, NULL);
		return;
	}
	if (tab_meshes_menu_uv_unwrap(NULL)) {
		return;
	}
	tab_meshes_menu_origin(NULL);
}

void tab_meshes_draw_context_menu() {
	i32            i = _tab_meshes_draw_i;
	mesh_object_t *o = g_project->_->paint_objects->buffer[i];

	if (ui_menu_button(tr("Export"), "", ICON_EXPORT)) {
		g_context->export_mesh_index = i + 1;
		box_export_show_mesh();
		return;
	}
	if (tab_meshes_menu_delete()) {
		return;
	}
	if (ui_menu_button(tr("Duplicate"), "ctrl+d", ICON_DUPLICATE)) {
		ops_mesh_duplicate();
		return;
	}
	if (ops_mesh_data_is_shared(o->data) && ui_menu_button(tr("Make Unique"), "", ICON_NONE)) {
		ops_mesh_unshare_data(o);
		ops_mesh_merge(NULL);
		ops_uv_uvmap_cached       = false;
		ops_uv_trianglemap_cached = false;
		ops_uv_seammap_cached     = false;
		ops_uv_dilatemap_cached   = false;
		g_context->ddirty          = 2;
		return;
	}
	if (ui_menu_button(tr("Edit Script"), "", ICON_EDIT)) {
		tab_timeline_edit_script(g_project->_->layers->length + i, 0);
		return;
	}
	if (ui_menu_button(tr("Edit Timeline"), "", ICON_NONE)) {
		tab_timeline_edit_mesh(o);
		return;
	}
	if (ui_menu_button(tr("Edit Nodes"), "", ICON_NONE)) {
		if (!ui_nodes_show || ui_nodes_canvas_type != CANVAS_TYPE_MESH) {
			ui_base_show_mesh_nodes();
		}
		return;
	}
	if (nodes_mesh_has_nodes(o) && ui_menu_button(tr("Apply Nodes"), "", ICON_NONE)) {
		nodes_mesh_apply(o);
		g_context->ddirty = 2;
		return;
	}

	ui_menu_separator();

	if (ui_menu_button(tr("Split"), "", ICON_NONE)) {
		sys_notify_on_next_frame(ops_mesh_split, o);
		return;
	}

	// Geometry actions apply to the mesh and its children
	if (tab_meshes_menu_uv_unwrap(o)) {
		return;
	}

	if (ui_menu_sub_button(tr("Calculate Normals"))) {
		ui_menu_sub_begin(2);
		if (ui_menu_button(tr("Smooth"), "", ICON_NONE)) {
			ops_mesh_calc_normals(ops_mesh_get_hierarchy(o), true);
			g_context->ddirty = 2;
		}
		if (ui_menu_button(tr("Flat"), "", ICON_NONE)) {
			ops_mesh_calc_normals(ops_mesh_get_hierarchy(o), false);
			g_context->ddirty = 2;
		}
		ui_menu_sub_end();
	}

	tab_meshes_menu_modifiers(o);

	if (ui_menu_button(tr("Apply Transform"), "", ICON_NONE)) {
		mesh_object_t_array_t *objects = ops_mesh_get_hierarchy(o);
		ops_mesh_apply_transform(o);
		for (i32 j = 0; j < objects->length; ++j) {
			tab_meshes_delete_preview(objects->buffer[j]);
		}
		array_delete(objects);
		g_context->ddirty = 2;
		return;
	}

	if (ui_menu_sub_button(tr("Rotate"))) {
		ui_menu_sub_begin(3);
		if (ui_menu_button(tr("X"), "", ICON_NONE)) {
			ops_mesh_swap_axis(ops_mesh_get_hierarchy(o), 1, 2);
			g_context->ddirty = 2;
			ui_menu_keep_open = true;
		}
		if (ui_menu_button(tr("Y"), "", ICON_NONE)) {
			ops_mesh_swap_axis(ops_mesh_get_hierarchy(o), 2, 0);
			g_context->ddirty = 2;
			ui_menu_keep_open = true;
		}
		if (ui_menu_button(tr("Z"), "", ICON_NONE)) {
			ops_mesh_swap_axis(ops_mesh_get_hierarchy(o), 0, 1);
			g_context->ddirty = 2;
			ui_menu_keep_open = true;
		}
		ui_menu_sub_end();
	}

	if (tab_meshes_menu_origin(o)) {
		return;
	}

	ui_menu_separator();

	transform_t *t = o->base->transform;

	ui_row4();
	ui_text("Loc", UI_ALIGN_LEFT, 0x00000000);
	tab_meshes_draw_transform_loc(o, "menu");

	ui_row4();
	ui_text("Rot", UI_ALIGN_LEFT, 0x00000000);
	tab_meshes_draw_transform_rot(o, "menu");

	ui_row4();
	ui_text("Scale", UI_ALIGN_LEFT, 0x00000000);
	tab_meshes_draw_transform_scale(o, "menu");

	ui_row4();
	ui_text("Dim", UI_ALIGN_LEFT, 0x00000000);

	// Edits the scale that gives the typed size
	vec4_t dim  = transform_dim(t);
	vec4_t prev = dim;
	ui_push_id((ui_id_t) "dim");
	bool changed = tab_meshes_float_input(&dim.x, &t->scale.x, "X");
	changed |= tab_meshes_float_input(&dim.y, &t->scale.y, "Y");
	changed |= tab_meshes_float_input(&dim.z, &t->scale.z, "Z");
	ui_pop_id();

	if (changed) {
		vec4_t prev_scale = t->scale;
		t->scale.x        = prev.x != 0.0 ? t->scale.x * dim.x / prev.x : t->scale.x;
		t->scale.y        = prev.y != 0.0 ? t->scale.y * dim.y / prev.y : t->scale.y;
		t->scale.z        = prev.z != 0.0 ? t->scale.z * dim.z / prev.z : t->scale.z;
		history_object_transform(o, t->loc, t->rot, prev_scale);
		transform_build_matrix(t);
		transform_compute_dim(t);
		ops_mesh_transform_changed();
		g_context->ddirty = 2;
	}

	// Material override
	string_array_t *mat_combo = string_array_create(0);
	string_array_push(mat_combo, ""); // Empty = use painted layers
	for (i32 mi = 0; mi < g_project->_->materials->length; ++mi) {
		string_array_push(mat_combo, g_project->_->materials->buffer[mi]->canvas->name);
	}

	ui_push_id((ui_id_t)o);

	i32 mat = tab_meshes_get_linked_override(o) + 1; // 0 = none
	ui_set_next_id(1);
	ui_combo(&mat, mat_combo, tr("Material"), true, UI_ALIGN_LEFT, false);
	bool mat_changed = ui_item_changed();
	array_free(mat_combo);
	free(mat_combo);
	if (mat_changed) {
		tab_meshes_set_linked_override(o, mat - 1);
		g_context->ddirty         = 2;
		g_context->rtdirty        = 2;
		g_project->mesh_materials = i32_array_create(0);
	}

	// Parent
	string_array_t *parent_combo = string_array_create(0);
	string_array_push(parent_combo, ""); // Empty = no parent
	i32 parent_idx = 0;
	for (i32 pi = 0; pi < g_project->_->paint_objects->length; ++pi) {
		mesh_object_t *p = g_project->_->paint_objects->buffer[pi];
		string_array_push(parent_combo, p->base->name);
		if (o->base->parent == p->base) {
			parent_idx = pi + 1;
		}
	}

	ui_set_next_id(2);
	ui_combo(&parent_idx, parent_combo, tr("Parent"), true, UI_ALIGN_LEFT, false);
	bool parent_changed = ui_item_changed();
	array_free(parent_combo);
	free(parent_combo);
	if (parent_changed) {
		object_t *new_parent = parent_idx == 0 ? NULL : g_project->_->paint_objects->buffer[parent_idx - 1]->base;
		object_set_parent(o->base, new_parent);
		tab_meshes_sort_hierarchy();
		g_project->mesh_parents = i32_array_create(0);
		g_context->ddirty       = 2;
	}

	// Physics
	i32             shape      = ops_physics_get_shape(o->base);
	string_array_t *phys_combo = string_array_create(0);
	string_array_push(phys_combo, ""); // Empty = no physics
	string_array_push(phys_combo, tr("Box"));
	string_array_push(phys_combo, tr("Sphere"));
	string_array_push(phys_combo, tr("Terrain"));
	string_array_push(phys_combo, tr("Mesh"));
	string_array_push(phys_combo, tr("Wind"));
	string_array_push(phys_combo, tr("Attractor"));
	string_array_push(phys_combo, tr("Domain"));

	i32 phys = shape + 1; // 0 = none
	ui_set_next_id(3);
	ui_combo(&phys, phys_combo, tr("Physics"), true, UI_ALIGN_LEFT, false);
	bool phys_changed = ui_item_changed();
	array_free(phys_combo);
	free(phys_combo);
	if (phys_changed) {
		shape        = phys - 1;
		bool dynamic = shape == PHYSICS_SHAPE_BOX || shape == PHYSICS_SHAPE_SPHERE || shape == PHYSICS_SHAPE_WIND || shape == PHYSICS_SHAPE_ATTRACTOR;
		ops_physics_set(o->base, shape, shape < 0 ? 0.0 : (dynamic ? 1.0 : 0.0));
		g_project->mesh_physics_shapes = i32_array_create(0);
	}

	if (shape >= 0 && shape != PHYSICS_SHAPE_DOMAIN) {
		f32 mass = ops_physics_get_mass(o->base);
		ui_set_next_id(4);
		bool field = shape >= PHYSICS_SHAPE_WIND; // Wind speed or pull, negative turns it around
		f32  max   = field ? 10.0 : 1000.0;       // Mass in kg
		ui_slider(&mass, field ? tr("Strength") : tr("Mass"), field ? -10.0 : 0.0, max, true, 100, true, UI_ALIGN_LEFT, true);
		if (ui_item_changed()) {
			ops_physics_set_mass(o->base, mass);
			g_project->mesh_physics_shapes = i32_array_create(0);
			ui_menu_keep_open              = true;
		}
	}

	ui_pop_id();

	if (g_ui->changed || g_ui->is_typing) {
		ui_menu_keep_open = true;
	}
}

void tab_meshes_draw_edit() {
	if (ui_menu_button(tr("UV Unwrap"), "", ICON_NONE)) {
		project_unwrap_mesh_box(NULL);
	}

	if (ui_menu_button(tr("Edit UV Map"), "", ICON_NONE)) {
		ui_base_show_2d_view(VIEW_2D_TYPE_UVMAP);
	}

	ui_menu_separator();

	if (ui_menu_button(tr("Sort"), "", ICON_NONE)) {
		tab_meshes_sort_by_name();
	}

	if (ui_menu_button(tr("Select All"), "", ICON_NONE)) {
		tab_meshes_select_range(0, g_project->_->paint_objects->length - 1);
		ui_dock_redraw(TAB_AREA_SIDEBAR0);
	}

	if (ui_menu_button(tr("Select Visible"), "", ICON_NONE)) {
		tab_meshes_select_visible(true);
	}

	if (ui_menu_button(tr("Select Hidden"), "", ICON_NONE)) {
		tab_meshes_select_visible(false);
	}

	if (ui_menu_button(tr("Invert Selection"), "", ICON_NONE)) {
		tab_meshes_select_invert();
	}
}

mesh_object_t *tab_meshes_append_shape(char *mesh_name) {
	mesh_data_t *md = ops_shape_make_data(mesh_name);
	if (md != NULL) {
		return tab_meshes_append_data(md);
	}
	buffer_t *b         = iron_load_blob(string("%smeshes/%s.arm", data_path(), mesh_name));
	scene_t  *scene_raw = armpack_decode(b);
	return tab_meshes_append_data(mesh_data_create(scene_raw->mesh_datas->buffer[0]));
}

mesh_object_t *tab_meshes_append_data(mesh_data_t *md) {
	mesh_object_t *mo = scene_add_mesh_object(md, g_project->_->paint_objects->buffer[0]->material, NULL);

	// The shape stays at the scene root
	g_project->mesh_parents = i32_array_create(0);

	// Ensure unique name
	mo->base->name = string_copy(_import_mesh_unique_name(md->name));

	mo->base->transform->has_dim = true; // Keeps the default 2 unit bounds, never measured
	any_array_push(g_project->_->paint_objects, mo);
	tab_stages_add_object(mo->base->name);
	g_context->paint_object = mo;
	sculpt_sync_objects();
	ops_mesh_merge(NULL);
	return mo;
}

static icon_t tab_meshes_mesh_name_to_icon(char *s) {
	if (starts_with(s, "cube"))
		return ICON_CUBE;
	if (starts_with(s, "cone"))
		return ICON_CONE;
	if (starts_with(s, "cylinder"))
		return ICON_CYLINDER;
	if (starts_with(s, "torus"))
		return ICON_TORUS;
	if (starts_with(s, "plane"))
		return ICON_PLANE;
	if (starts_with(s, "sphere"))
		return ICON_UVSPHERE;
	if (starts_with(s, "capsule"))
		return ICON_CAPSULE;
	if (starts_with(s, "empty"))
		return ICON_EMPTY;
	return ICON_NONE;
}

void tab_meshes_draw_new() {
	project_fetch_default_meshes();
	for (i32 i = 0; i < project_default_mesh_list->length; ++i) {
		if (ui_menu_button(project_default_mesh_list->buffer[i], "", tab_meshes_mesh_name_to_icon(project_default_mesh_list->buffer[i]))) {
			tab_meshes_append_shape(project_default_mesh_list->buffer[i]);
		}
	}
}

void tab_meshes_make_preview(mesh_object_t *o) {
	if (tab_timeline_playing || array_index_of((any_array_t *)g_project->_->paint_objects, o) < 0) {
		return;
	}
	if (tab_meshes_preview_map == NULL) {
		tab_meshes_preview_map = any_map_create();
	}

	char          *uid_key = i32_to_string(o->base->uid);
	gpu_texture_t *image   = any_map_get(tab_meshes_preview_map, uid_key);
	if (image == NULL) {
		image = gpu_create_render_target(ops_render_material_preview_size, ops_render_material_preview_size, GPU_TEXTURE_FORMAT_RGBA64);
		any_map_set(tab_meshes_preview_map, string_copy(uid_key), image);
	}

	g_context->material_preview = true;
	i32 _ddirty                 = g_context->ddirty;

	slot_material_t *mat = calloc(1, sizeof(slot_material_t));
	mat->image           = image;
	mat->image_icon      = gpu_create_render_target(50, 50, GPU_TEXTURE_FORMAT_RGBA64);
	mat->preview_ready   = true;
	mat->canvas          = armpack_decode(slot_material_default_canvas);
	mat->canvas          = ops_clone_canvas(mat->canvas); // Clone to create GC references

	slot_material_t *_material = g_context->material;
	g_context->material        = mat;

	mesh_object_t_array_t *_scene_meshes = scene_meshes;
	scene_meshes                         = any_array_create_from_raw((void *[]){o}, 1);

	mesh_object_t *painto   = g_context->paint_object;
	g_context->paint_object = o;

	shader_data_t *_override = o->material;
	o->material              = g_project->_->materials->buffer[0]->data;

	g_context->saved_camera = scene_camera->base->transform->local;
	mat4_t m =
	    (mat4_t){0.9146286343879498, 0.404295023959927,   0.000007410128652369705, 0, -0.0032648027153306235, 0.007367569133732468, 0.9999675337275382,   0,
		         0.404281837254303,  -0.9145989516155143, 0.008058532943908717,    0, 0.4659988049397712,     -1.0687517188018691,  0.015935682577325486, 1};
	transform_set_matrix(scene_camera->base->transform, m);
	{
		// Orbit up to look at the mesh from above
		quat_t q                           = quat_from_axis_angle(camera_object_right(scene_camera), -0.45);
		scene_camera->base->transform->loc = vec4_apply_quat(scene_camera->base->transform->loc, q);
		scene_camera->base->transform->rot = quat_mult(q, scene_camera->base->transform->rot);
		transform_build_matrix(scene_camera->base->transform);
	}
	f32 saved_fov           = scene_camera->data->fov;
	scene_camera->data->fov = 0.4;
	viewport_update_camera_type(CAMERA_TYPE_PERSPECTIVE);

	gpu_texture_t *_envmap = scene_world->_->envmap;
	scene_world->_->envmap = g_context->preview_envmap;

	ops_render_preview_lighting_begin(0.33, 0.43);

	i32 _last_w         = _render_path_last_w;
	i32 _last_h         = _render_path_last_h;
	_render_path_last_w = ops_render_material_preview_size;
	_render_path_last_h = ops_render_material_preview_size;
	camera_object_build_proj(scene_camera, -1.0);
	camera_object_build_mat(scene_camera);

	// Fit into camera
	vec4_t    saved_scale   = o->base->transform->scale;
	vec4_t    saved_loc     = o->base->transform->loc;
	quat_t    saved_rot     = o->base->transform->rot;
	object_t *saved_parent  = o->base->parent;
	bool      saved_visible = o->base->visible;
	o->base->visible        = true; // Preview hidden meshes too
	{
		// Bounds of the mesh as placed in the scene, shared meshes get their shape from the object scale
		mat4_t world = o->base->transform->world;
		vec4_t lmin;
		vec4_t lmax;
		mesh_data_calculate_aabb_min_max(o->data, &lmin, &lmax);
		vec4_t corners[8];
		vec4_t wmin = (vec4_t){FLT_MAX, FLT_MAX, FLT_MAX, 0.0};
		vec4_t wmax = (vec4_t){-FLT_MAX, -FLT_MAX, -FLT_MAX, 0.0};
		for (i32 i = 0; i < 8; ++i) {
			corners[i] = (vec4_t){(i & 1) ? lmax.x : lmin.x, (i & 2) ? lmax.y : lmin.y, (i & 4) ? lmax.z : lmin.z, 1.0};
			vec4_t c   = vec4_apply_mat4(corners[i], world);
			wmin       = (vec4_t){math_min(wmin.x, c.x), math_min(wmin.y, c.y), math_min(wmin.z, c.z), 0.0};
			wmax       = (vec4_t){math_max(wmax.x, c.x), math_max(wmax.y, c.y), math_max(wmax.z, c.z), 0.0};
		}
		vec4_t center = (vec4_t){(wmin.x + wmax.x) / 2.0f, (wmin.y + wmax.y) / 2.0f, (wmin.z + wmax.z) / 2.0f, 0.0};
		vec4_t loc    = mat4_get_loc(world);
		f32    diag   = vec4_len((vec4_t){wmax.x - wmin.x, wmax.y - wmin.y, wmax.z - wmin.z, 0.0});
		f32    s      = 0.4 / math_max(diag, 0.0001); // Bounding sphere fits the view
		mat4_t m      = mat4_identity();
		for (i32 iter = 0; iter < 4; ++iter) {
			m       = mat4_mult(world, s);
			m       = mat4_set_loc(m, (vec4_t){s * (loc.x - center.x), s * (loc.y - center.y), s * (loc.z - center.z), 1.0});
			m.m[15] = 1.0;
			// Scale until the projected bounds fill the view
			f32 extent = 0.0;
			for (i32 i = 0; i < 8; ++i) {
				vec4_t c = vec4_apply_mat4(vec4_apply_mat4(corners[i], m), scene_camera->vp);
				extent   = math_max(extent, math_max(math_abs(c.x / c.w), math_abs(c.y / c.w)));
			}
			s *= 0.85 / math_max(extent, 0.0001);
		}
		o->base->parent = NULL; // Parent transform is already in world
		transform_set_matrix(o->base->transform, m);
	}

	make_material_parse_mesh_preview_material();
	void (*_commands)(void) = render_path_commands;
	render_path_commands    = render_path_preview_commands_preview;
	render_path_render_frame();
	render_path_commands = _commands;

	g_context->material_preview = false;
	_render_path_last_w         = _last_w; // Keep a pending viewport resize
	_render_path_last_h         = _last_h;

	// Restore
	o->base->parent           = saved_parent;
	o->base->visible          = saved_visible;
	o->base->transform->scale = saved_scale;
	o->base->transform->loc   = saved_loc;
	o->base->transform->rot   = saved_rot;
	transform_build_matrix(o->base->transform);

	o->material = _override;

	scene_meshes            = _scene_meshes;
	g_context->paint_object = painto;

	transform_set_matrix(scene_camera->base->transform, g_context->saved_camera);
	viewport_update_camera_type(g_context->camera_type);
	scene_camera->data->fov = saved_fov;
	camera_object_build_proj(scene_camera, -1.0);
	camera_object_build_mat(scene_camera);

	scene_world->_->envmap = _envmap;
	ops_render_preview_lighting_end();

	g_context->material = _material;
	gpu_delete_texture(mat->image_icon);

	make_material_parse_mesh_material();
	g_context->ddirty = _ddirty > 0 ? _ddirty : 0;
}

static char *tab_meshes_mesh_info(mesh_object_t *o, i32 i) {
	i32 owner = ops_mesh_data_owner(o->data);
	if (!ops_mesh_data_is_shared(o->data)) {
		return o->base->name;
	}
	if (owner == i) {
		// Mesh data linked by other objects
		return o->base->name;
	}
	return string_tmp("%s@%s", o->base->name, g_project->_->paint_objects->buffer[owner]->base->name);
}

void tab_meshes_draw_mesh_slot(mesh_object_t *o, i32 i) {
	i32 step   = g_theme->ELEMENT_H;
	f32 center = (step / 2.0) * UI_SCALE();
	f32 uiw    = g_ui->_w;
	f32 uix    = g_ui->_x;
	f32 uiy    = g_ui->_y;

	if (base_is_dragging && base_drag_material != NULL && context_in_meshes()) {
		f32 absy = g_ui->_window_y + g_ui->_y;
		if (mouse_y > absy && mouse_y < absy + step * 2) {
			tab_meshes_material_drop_index = i;
			ui_rect_round(1, 0, g_ui->_w / (float)UI_SCALE() - 2, step * 2, g_theme->HIGHLIGHT_COL, 2);
		}
	}

	// Highlight drag destination
	if (base_is_dragging && base_drag_mesh != NULL && context_in_meshes()) {
		f32 absy   = g_ui->_window_y + g_ui->_y;
		f32 checkw = (g_ui->_window_w / 100.0 * 8) / (float)UI_SCALE();
		f32 w      = (g_ui->_window_w / (float)UI_SCALE() - 2) - checkw;
		if (mouse_y > absy + step && mouse_y < absy + step * 3) {
			g_context->drag_dest = i + 1; // Insert after this slot
			ui_fill(checkw, step * 2, w, 2 * UI_SCALE(), g_theme->HIGHLIGHT_COL);
		}
		else if (i == 0 && mouse_y < absy + step) {
			g_context->drag_dest = 0; // Insert before the first slot
			ui_fill(checkw, 0, w, 2 * UI_SCALE(), g_theme->HIGHLIGHT_COL);
		}
	}

	// Eye icon
	f32_array_t *row = f32_array_create_from_raw_tmp(
	    (f32[]){
	        0.08,
	    },
	    1);
	ui_row(row);
	gpu_texture_t *icons = resource_get("icons.k");
	rect_t        *r     = resource_tile18(icons, o->base->visible ? ICON18_EYE_ON : ICON18_EYE_OFF);
	g_ui->_x             = uix + 4;
	g_ui->_y             = uiy + 3 + center;
	i32 col              = g_theme->HOVER_COL + 0x00282828;
	if (ui_sub_image(icons, col, 18 * UI_SCALE(), r->x, r->y, r->w, r->h) == UI_STATE_RELEASED) {
		tab_meshes_toggle_visible(o);
	}

	// Nested offset
	i32 depth = tab_meshes_depth(o);
	f32 offx  = depth * 14 * UI_SCALE();

	// Mesh icon
	i32 icon_h = (UI_ELEMENT_H() - 3) * 2;
	g_ui->_x   = uix + uiw * 0.08 + offx;
	for (i32 d = 0; d < depth; ++d) {
		g_ui->_x += (icon_h - icon_h * 0.9) / 2.0;
		icon_h *= 0.9;
	}
	g_ui->_y = uiy + 3;
	g_ui->_w = math_max(uiw * 0.16, icon_h);

	char          *uid_key = i32_to_string(o->base->uid);
	gpu_texture_t *preview = tab_meshes_preview_map != NULL ? any_map_get(tab_meshes_preview_map, uid_key) : NULL;
	if (preview != NULL) {
		ui_image(preview, 0xffffffff, icon_h);
		if (g_ui->is_hovered) {
			ui_tooltip_image(preview, 0);
			ui_tooltip(tab_meshes_mesh_info(o, i));
		}
	}
	else {
		rect_t *rect = resource_tile50(icons, ICON_CUBE);
		ui_sub_image(icons, g_theme->BUTTON_COL, icon_h, rect->x, rect->y, rect->w, rect->h);
		if (!tab_timeline_playing) {
			sys_notify_on_next_frame(tab_meshes_make_preview, o);
		}
	}

	// Material override
	bool has_children = tab_meshes_has_children(o);
	i32  override_idx = tab_meshes_get_linked_override(o);
	f32  right_edge   = has_children ? uix + uiw * 0.90 : uix + uiw;
	f32  name_right   = right_edge;
	if (override_idx >= 0 && override_idx < g_project->_->materials->length) {
		slot_material_t *slot  = g_project->_->materials->buffer[override_idx];
		i32              mat_h = icon_h * 0.9;
		g_ui->_x               = right_edge - mat_h - 10 * UI_SCALE();
		g_ui->_y               = uiy + 5;
		g_ui->_w               = mat_h;
		name_right -= mat_h + 8 * UI_SCALE();
		gpu_texture_t *micon = slot->preview_ready ? slot->image_icon : NULL;
		if (micon != NULL && ui_image(micon, 0xffffffff, mat_h) == UI_STATE_RELEASED) {
			context_select_material(override_idx);
		}
		if (g_ui->is_hovered) {
			ui_tooltip(slot->canvas->name);
		}
	}

	// Mesh name
	f32 name_x = math_max(uix + uiw * 0.25 + offx, uix + uiw * 0.08 + offx + icon_h + 4 * UI_SCALE());
	g_ui->_x   = name_x;
	g_ui->_y   = uiy + center;
	g_ui->_w   = name_right - name_x;

	bool over_name = g_ui->input_x > g_ui->_window_x + name_x && g_ui->input_x < g_ui->_window_x + name_right;

	if (tab_meshes_mesh_name_edit == o->base->uid) {
		tab_meshes_mesh_name = string_copy(o->base->name);
		char *new_name       = ui_text_input(&tab_meshes_mesh_name, "", UI_ALIGN_LEFT, true, false);
		if (g_ui->text_selected_id != ui_widget_id(&tab_meshes_mesh_name, UI_ID_TEXT)) {
			tab_meshes_mesh_name_edit = -1;
			if (string_equals(new_name, "") && tab_meshes_mesh_name_prev != NULL) {
				new_name = tab_meshes_mesh_name_prev;
			}
			new_name = ops_mesh_unique_name(o, new_name);
		}
		ops_mesh_rename(o, new_name);
	}
	else {
		ui_text(o->base->name, UI_ALIGN_LEFT, 0x00000000);

		// Row interaction
		f32  row_left = uix + uiw * 0.08;
		bool hovered  = g_ui->enabled && g_ui->input_enabled && g_ui->input_x > g_ui->_window_x + row_left && g_ui->input_x < g_ui->_window_x + uix + uiw &&
		                g_ui->input_y > g_ui->_window_y + uiy && g_ui->input_y < g_ui->_window_y + uiy + step * 2 * UI_SCALE() &&
		                g_ui->input_y > g_ui->_window_y + g_ui->window_header_h;
		if (hovered) {
			ui_tooltip(tab_meshes_mesh_info(o, i));
			if (g_ui->input_started || g_ui->input_released_r) {
				context_deselected_uid = -1;
			}
			if (g_ui->input_started && g_ui->is_ctrl_down) {
				tab_meshes_select_toggle(o);
				ui_header_handle->redraws = 2;
			}
			else if (g_ui->input_started && g_ui->is_shift_down) {
				tab_meshes_select_range(array_index_of(g_project->_->paint_objects, g_context->paint_object), i);
			}
			else if (g_ui->input_started) {
				tab_meshes_clear_selected();
				g_context->paint_object   = o;
				ui_header_handle->redraws = 2;
				tab_meshes_set_drag_mesh(o, -(mouse_x - uix - g_ui->_window_x - 3), -(mouse_y - uiy - g_ui->_window_y + 1));
			}
			if (g_ui->input_released) {
				if (sys_time() - g_context->select_time < 0.2) {
					if (over_name) {
						// Double click name to rename
						tab_meshes_mesh_name_edit = o->base->uid;
						tab_meshes_mesh_name      = string_copy(o->base->name);
						tab_meshes_mesh_name_prev = tab_meshes_mesh_name;
						ui_start_text_edit(&tab_meshes_mesh_name, UI_ALIGN_LEFT);
					}
					else if (g_ui->input_x < g_ui->_window_x + name_x) {
						// Double click icon to toggle nodes
						ui_base_show_mesh_nodes();
					}
				}
				if (sys_time() - g_context->select_time > 0.2) {
					g_context->select_time = sys_time();
				}
			}
			if (g_ui->input_released_r && tab_meshes_is_selected(o)) {
				ui_menu_draw(&tab_meshes_draw_context_menu_selected, -1, -1);
			}
			else if (g_ui->input_released_r) {
				tab_meshes_clear_selected();
				g_context->paint_object   = o;
				ui_header_handle->redraws = 2;
				_tab_meshes_draw_i        = i;
				ui_menu_draw(&tab_meshes_draw_context_menu, -1, -1);
			}
		}

		bool in_focus = g_ui->input_x > g_ui->_window_x && g_ui->input_x < g_ui->_window_x + g_ui->_window_w && g_ui->input_y > g_ui->_window_y &&
		                g_ui->input_y < g_ui->_window_y + g_ui->_window_h;
		if (in_focus && !g_ui->is_typing && g_ui->is_delete_down && g_project->_->paint_objects->length > 1) {
			g_ui->is_delete_down = false;
			sys_notify_on_next_frame(&tab_meshes_delete_selected_next_frame, NULL);
		}
		if (in_focus && g_ui->is_ctrl_down && g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_D) {
			g_ui->is_key_pressed = false;
			sys_notify_on_next_frame(&tab_meshes_duplicate_next_frame, NULL);
		}
	}

	// Panel
	if (has_children) {
		g_ui->_x      = uix + uiw * 0.90;
		g_ui->_y      = uiy + center;
		g_ui->_w      = uiw * 0.15;
		bool expanded = !tab_meshes_is_collapsed(o);
		ui_panel(&expanded, "", false, false, true);
		tab_meshes_set_collapsed(o, !expanded);
	}

	g_ui->_x = uix;
	g_ui->_y = uiy + step * 2 * UI_SCALE();
	g_ui->_w = uiw;

	// Separator line
	ui_fill(0, 0, (g_ui->_w / (float)UI_SCALE() - 2), 1 * UI_SCALE(), g_theme->SEPARATOR_COL);

	// Highlight selected
	if (g_context->paint_object == o || tab_meshes_is_selected(o)) {
		ui_rect_round(1, -step * 2 - 1, g_ui->_w / (float)UI_SCALE() - 2, step * 2 + 1, g_theme->HIGHLIGHT_COL, 2);
	}
}

void tab_meshes_highlight_odd_lines() {
	i32 step   = g_theme->ELEMENT_H * 2;
	i32 full_h = g_ui->_window_h - g_ui->current_window->scroll_offset;
	for (i32 i = 0; i < math_floor(full_h / (float)step); ++i) {
		if (i % 2 == 0) {
			ui_fill(0, i * step, (g_ui->_w / (float)UI_SCALE() - 2), step, base_darker(g_theme->WINDOW_BG_COL, 0x00040404));
		}
	}
}

static void tab_meshes_scroll_to_slot(i32 index) {
	i32 row = 0;
	for (i32 i = 0; i < index; ++i) {
		if (!tab_meshes_slot_hidden(g_project->_->paint_objects->buffer[i])) {
			++row;
		}
	}
	f32 slot_h = g_theme->ELEMENT_H * 2 * UI_SCALE();
	f32 top    = g_ui->window_header_h + g_ui->current_window->scroll_offset + 2 + row * slot_h;
	if (top < g_ui->window_header_h) {
		g_ui->current_window->scroll_offset += g_ui->window_header_h - top;
	}
	else if (top + slot_h > g_ui->_window_h) {
		g_ui->current_window->scroll_offset -= top + slot_h - g_ui->_window_h;
	}
}

static mesh_object_t *tab_meshes_reveal_pending = NULL;

void tab_meshes_reveal_slot(mesh_object_t *o) {
	object_t *p = o->base->parent;
	for (i32 i = 0; p != NULL && p != _scene_root && i < 4; ++i) {
		mesh_object_t *po = p->ext_type != NULL && string_equals(p->ext_type, "mesh_object_t") ? p->ext : NULL;
		if (po != NULL) {
			tab_meshes_set_collapsed(po, false);
		}
		p = p->parent;
	}
	tab_meshes_reveal_pending = o;
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
}

void tab_meshes_draw(i32 *htab) {
	if (ui_tab(htab, tr("Meshes"), false, -1, false) && g_ui->_window_h > ui_statusbar_default_h * UI_SCALE()) {

		bool in_window = ui_input_in_rect(g_ui->_window_x, g_ui->_window_y, g_ui->_window_w, g_ui->_window_h);
		if (in_window && g_ui->is_ctrl_down && g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_F) {
			tab_meshes_search_show  = true;
			tab_meshes_search_focus = true;
			g_ui->is_key_pressed    = false;
			g_ui->key_code          = 0;
		}

		ui_begin_sticky();
		f32_array_t *row = f32_array_create_from_raw_tmp(
		    (f32[]){
		        -64,
		        -64,
		        -64,
		    },
		    3);
		ui_row(row);

		if (ui_icon_button(tr("New"), ICON_PLUS, UI_ALIGN_CENTER)) {
			ui_menu_draw(&tab_meshes_draw_new, -1, -1);
		}
		if (ui_icon_button(tr("Import"), ICON_IMPORT, UI_ALIGN_CENTER)) {
			project_import_mesh(true, NULL);
		}
		if (g_ui->is_hovered)
			ui_tooltip(tr("Import mesh file"));

		if (ui_icon_button(tr("Edit"), ICON_EDIT, UI_ALIGN_CENTER)) {
			ui_menu_draw(&tab_meshes_draw_edit, -1, -1);
		}

		if (tab_meshes_search_show) {
			bool search_selected = g_ui->text_selected_id == ui_widget_id(&tab_meshes_search, UI_ID_TEXT);
			ui_text_input(&tab_meshes_search, tr("Search"), UI_ALIGN_LEFT, true, true);
			if (g_ui->is_hovered) {
				ui_tooltip(tr("esc to cancel"));
			}
			if (tab_meshes_search_focus) { // Ctrl+f to open
				tab_meshes_search_focus = false;
				ui_start_text_edit(&tab_meshes_search, UI_ALIGN_LEFT);
				g_ui->cursor_x         = string_length(tab_meshes_search);
				g_ui->highlight_anchor = 0;
			}
			if ((search_selected || in_window) && g_ui->is_escape_down) {
				tab_meshes_search_show = false;
				tab_meshes_search      = "";
			}
		}

		ui_end_sticky();
		g_ui->_y += 2;

		tab_meshes_highlight_odd_lines();

		tab_meshes_material_drop_index = -1;

		tab_meshes_validate_selected();
		if (in_window && !g_ui->is_typing && g_ui->is_ctrl_down && g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_A) {
			g_ui->is_key_pressed = false;
			tab_meshes_select_range(0, g_project->_->paint_objects->length - 1);
			ui_dock_redraw(TAB_AREA_SIDEBAR0);
		}

		// F2 to rename the selected mesh
		mesh_object_t *sel = g_context->paint_object;
		if (in_window && !g_ui->is_typing && g_ui->is_key_pressed && g_ui->key_code == KEY_CODE_F2 && sel != NULL && !tab_meshes_slot_hidden(sel)) {
			g_ui->is_key_pressed      = false;
			tab_meshes_mesh_name_edit = sel->base->uid;
			tab_meshes_mesh_name      = string_copy(sel->base->name);
			tab_meshes_mesh_name_prev = tab_meshes_mesh_name;
			ui_start_text_edit(&tab_meshes_mesh_name, UI_ALIGN_LEFT);
			tab_meshes_scroll_to_slot(array_index_of(g_project->_->paint_objects, sel));
		}

		for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
			mesh_object_t *o = g_project->_->paint_objects->buffer[i];
			if (tab_meshes_slot_hidden(o)) {
				continue;
			}
			tab_meshes_draw_mesh_slot(o, i);
		}

		if (tab_meshes_reveal_pending != NULL) {
			i32 i = array_index_of(g_project->_->paint_objects, tab_meshes_reveal_pending);
			if (i >= 0 && !tab_meshes_slot_hidden(tab_meshes_reveal_pending)) {
				tab_meshes_scroll_to_slot(i);
				ui_dock_redraw(TAB_AREA_SIDEBAR0);
			}
			tab_meshes_reveal_pending = NULL;
		}

		if (in_window && !g_ui->is_typing && g_ui->is_key_pressed && (g_ui->key_code == KEY_CODE_UP || g_ui->key_code == KEY_CODE_DOWN)) {
			i32 step = g_ui->key_code == KEY_CODE_UP ? -1 : 1;
			i32 i    = array_index_of(g_project->_->paint_objects, g_context->paint_object);
			while ((i += step) >= 0 && i < g_project->_->paint_objects->length) {
				mesh_object_t *candidate = g_project->_->paint_objects->buffer[i];
				if (tab_meshes_slot_hidden(candidate)) {
					continue;
				}
				g_context->paint_object   = candidate;
				ui_header_handle->redraws = 2;
				ui_dock_redraw(TAB_AREA_SIDEBAR0);
				tab_meshes_scroll_to_slot(i);
				break;
			}
		}

		ui_node_params_draw(CANVAS_TYPE_MESH, &g_config->mesh_params);
	}
}

void tab_meshes_reset_preview_map() {
	tab_meshes_clear_selected();
	if (tab_meshes_collapsed != NULL) {
		array_delete(tab_meshes_collapsed);
		tab_meshes_collapsed = NULL;
	}

	if (tab_meshes_preview_map == NULL) {
		return;
	}

	any_array_t *keys = map_keys(tab_meshes_preview_map);
	for (i32 i = 0; i < keys->length; ++i) {
		gpu_texture_t *image = any_map_get(tab_meshes_preview_map, keys->buffer[i]);
		gpu_delete_texture(image);
		free(keys->buffer[i]);
	}
	array_free(keys);
	free(keys);
	map_free(tab_meshes_preview_map);
	tab_meshes_preview_map = NULL;
}
