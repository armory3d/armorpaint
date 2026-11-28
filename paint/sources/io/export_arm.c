
#include "../global.h"

static mesh_data_t *export_arm_named_mesh_data(mesh_object_t *p) {
	// Mesh data shared by linked duplicates is named after the object holding it
	if (string_equals(p->data->name, p->base->name)) {
		return p->data;
	}
	mesh_data_t *renamed = calloc(1, sizeof(mesh_data_t));
	*renamed             = *p->data;
	renamed->name        = string_copy(p->base->name);
	return renamed;
}

static mesh_data_t *export_arm_linked_mesh_data(mesh_object_t *p, i32 source_index) {
	mesh_data_t *md   = calloc(1, sizeof(mesh_data_t));
	md->name          = ops_mesh_link_name(source_index, p->base->name);
	md->scale_pos     = p->data->scale_pos;
	md->scale_tex     = p->data->scale_tex;
	md->vertex_arrays = any_array_create_from_raw((void *[]){}, 0);
	md->index_array   = u32_array_create(0);
	return md;
}

void export_arm_run_mesh(char *path, mesh_object_t_array_t *paint_objects) {
	mesh_data_t_array_t *mesh_datas = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < paint_objects->length; ++i) {
		mesh_object_t *p = paint_objects->buffer[i];
		any_array_push(mesh_datas, export_arm_named_mesh_data(p));
	}

	scene_t *raw    = calloc(1, sizeof(scene_t));
	raw->mesh_datas = mesh_datas;
	buffer_t *b     = ops_encode_scene(raw);

	if (!ends_with(path, ".arm")) {
		path = string("%s.arm", path);
	}
	iron_file_save_bytes(path, b, b->length + 1);
	array_free(b);
	free(b);
}

void export_arm_export_node(ui_node_t *n, asset_t_array_t *assets) {
	if (string_equals(n->type, "TEX_IMAGE")) {
		i32 index = n->buttons->buffer[0]->default_value->buffer[0];
		if (index < 0 || index >= g_project->_->assets->length) { // 9999 - Texture deleted
			n->buttons->buffer[0]->data = u8_array_create_from_string("");
			return;
		}
		n->buttons->buffer[0]->data = u8_array_create_from_string(base_combo_enum_texts(n->type)->buffer[index]);
		if (assets != NULL) {
			asset_t *asset = g_project->_->assets->buffer[index];
			if (array_index_of(assets, asset) == -1) {
				any_array_push(assets, asset);
			}
		}
	}
}

string_array_t *export_arm_assets_to_files(char *project_path, asset_t_array_t *assets) {
	string_array_t *texture_files = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < assets->length; ++i) {
		asset_t *a = assets->buffer[i];
#ifdef IRON_IOS
		bool same_drive = false;
#else
		bool same_drive = char_at(project_path, 0)[0] == char_at(a->file, 0)[0];
#endif
		// Convert image path from absolute to relative
		if (same_drive) {
			any_array_push(texture_files, path_to_relative(project_path, a->file));
		}
		else {
			any_array_push(texture_files, a->file);
		}
	}
	return texture_files;
}

string_array_t *export_arm_meshes_to_files(char *project_path) {
	string_array_t *mesh_files = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->mesh_assets->length; ++i) {
		char *file = g_project->mesh_assets->buffer[i];
#ifdef IRON_IOS
		bool same_drive = false;
#else
		bool same_drive = char_at(project_path, 0)[0] == char_at(file, 0)[0];
#endif
		// Convert mesh path from absolute to relative
		if (same_drive) {
			any_array_push(mesh_files, path_to_relative(project_path, file));
		}
		else {
			any_array_push(mesh_files, file);
		}
	}
	return mesh_files;
}

string_array_t *export_arm_fonts_to_files(char *project_path, slot_font_t_array_t *fonts) {
	string_array_t *font_files = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 1; i < fonts->length; ++i) {
		slot_font_t *f = fonts->buffer[i];
#ifdef IRON_IOS
		bool same_drive = false;
#else
		bool same_drive = char_at(project_path, 0)[0] == char_at(f->file, 0)[0];
#endif
		// Convert font path from absolute to relative
		if (same_drive) {
			any_array_push(font_files, path_to_relative(project_path, f->file));
		}
		else {
			any_array_push(font_files, f->file);
		}
	}
	return font_files;
}

string_array_t *export_arm_sounds_to_files(char *project_path, slot_sound_t_array_t *sounds) {
	string_array_t *sound_files = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < sounds->length; ++i) {
		slot_sound_t *f = sounds->buffer[i];
#ifdef IRON_IOS
		bool same_drive = false;
#else
		bool same_drive = char_at(project_path, 0)[0] == char_at(f->file, 0)[0];
#endif
		// Convert sound path from absolute to relative
		if (same_drive) {
			any_array_push(sound_files, path_to_relative(project_path, f->file));
		}
		else {
			any_array_push(sound_files, f->file);
		}
	}
	return sound_files;
}

static bool export_arm_show_progress = false;

static void export_arm_progress(f32 progress) {
	if (export_arm_show_progress) {
		ui_header_draw_progress(progress);
	}
}

static void export_arm_free_buffer(buffer_t *b) {
	if (b != NULL) {
		array_free(b);
		free(b);
	}
}

#define EXPORT_ARM_LAYER_SLOTS 4

typedef struct export_arm_layer_job {
	gpu_texture_t *tex;
	u32            size;
	buffer_t     **dst;
} export_arm_layer_job_t;

typedef struct export_arm_layer_slot {
	uint8_t         *pixels;
	volatile int32_t state; // 0 = free for readback, 1 = ready for encode, 2 = quit
	i32              job_index;
} export_arm_layer_slot_t;

typedef struct export_arm_layer_worker_arg {
	export_arm_layer_job_t  *jobs;
	export_arm_layer_slot_t *slot;
} export_arm_layer_worker_arg_t;

static void export_arm_layer_worker(void *arg) {
	export_arm_layer_worker_arg_t *a = arg;
	export_arm_layer_slot_t       *s = a->slot;
	for (;;) {
		while (iron_atomic_compare_exchange(&s->state, 0, 0)) {
		}
		if (iron_atomic_compare_exchange(&s->state, 2, 2)) {
			break;
		}
		export_arm_layer_job_t *job = &a->jobs[s->job_index];
		buffer_t                raw = {.buffer = s->pixels, .length = job->size, .capacity = job->size};
		*job->dst                   = lz4_encode(&raw);
		iron_atomic_exchange(&s->state, 0);
	}
}

static void export_arm_encode_layer_textures(export_arm_layer_job_t *jobs, i32 count, u32 max_size) {
	if (count == 0) {
		return;
	}
	u32 alloc_size = max_size > 0 ? max_size : 1;
	i32 slot_count = iron_hardware_threads();
	if (slot_count > EXPORT_ARM_LAYER_SLOTS) {
		slot_count = EXPORT_ARM_LAYER_SLOTS;
	}
	if (slot_count > count) {
		slot_count = count;
	}
	if (slot_count <= 1) {
		uint8_t *pixels = malloc(alloc_size);
		for (i32 j = 0; j < count; ++j) {
			gpu_get_render_target_pixels(jobs[j].tex, pixels);
			buffer_t raw = {.buffer = pixels, .length = jobs[j].size, .capacity = jobs[j].size};
			*jobs[j].dst = lz4_encode(&raw);
			export_arm_progress(0.1 + 0.6 * (j + 1) / (f32)count);
		}
		free(pixels);
		return;
	}

	export_arm_layer_slot_t       slots[EXPORT_ARM_LAYER_SLOTS];
	export_arm_layer_worker_arg_t args[EXPORT_ARM_LAYER_SLOTS];
	iron_thread_t                 threads[EXPORT_ARM_LAYER_SLOTS];
	for (i32 w = 0; w < slot_count; ++w) {
		slots[w].pixels    = malloc(alloc_size);
		slots[w].state     = 0;
		slots[w].job_index = -1;
		args[w].jobs       = jobs;
		args[w].slot       = &slots[w];
		iron_thread_init(&threads[w], export_arm_layer_worker, &args[w]);
	}

	for (i32 j = 0; j < count; ++j) {
		i32 w = -1;
		while (w < 0) {
			for (i32 k = 0; k < slot_count; ++k) {
				if (iron_atomic_compare_exchange(&slots[k].state, 0, 0)) {
					w = k;
					break;
				}
			}
		}
		gpu_get_render_target_pixels(jobs[j].tex, slots[w].pixels);
		slots[w].job_index = j;
		iron_atomic_exchange(&slots[w].state, 1);
		export_arm_progress(0.1 + 0.6 * (j + 1) / (f32)count);
	}

	for (i32 w = 0; w < slot_count; ++w) {
		while (!iron_atomic_compare_exchange(&slots[w].state, 0, 0)) {
		}
		iron_atomic_exchange(&slots[w].state, 2);
	}
	for (i32 w = 0; w < slot_count; ++w) {
		iron_thread_wait_and_destroy(&threads[w]);
		free(slots[w].pixels);
	}
}

static void export_arm_push_layer_job(export_arm_layer_job_t *jobs, i32 *count, u32 *max_size, gpu_texture_t *tex, buffer_t **dst) {
	if (tex == NULL) {
		return;
	}
	u32 sz           = (u32)tex->width * tex->height * gpu_texture_format_size(tex->format);
	jobs[(*count)++] = (export_arm_layer_job_t){.tex = tex, .size = sz, .dst = dst};
	if (sz > *max_size) {
		*max_size = sz;
	}
}

static void export_arm_add_meta(meta_t_array_t *metas, meta_t *m, meta_category_t category, i32 index) {
	if (meta_is_empty(m)) {
		return;
	}
	m->category = category;
	m->index    = index;
	any_array_push(metas, m);
}

// The entries are the live metas, the list is dropped right after the encode
static meta_t_array_t *export_arm_project_metas() {
	meta_t_array_t *metas = any_array_create(0);
	for (i32 category = 0; category < META_CATEGORY_COUNT; ++category) {
		i32 first = category == META_CATEGORY_FONT ? 1 : 0; // The built-in font is not saved
		for (i32 i = first; i < meta_count(category); ++i) {
			export_arm_add_meta(metas, meta_peek(category, i), category, i - first);
		}
	}
	return metas;
}

buffer_t *export_arm_encode_project(char *path) {
	// Path is where the project is imported from, asset paths are relative to it

	export_arm_progress(0.0);
	tab_timeline_prepare_save();
	tab_scripts_strip_trailing_whitespace();

	tools_t _tools  = g_config->tools;
	g_config->tools = TOOLS_PAINT;
	base_update_tools_nodes();

	ui_node_canvas_t_array_t *mnodes = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->materials->length; ++i) {
		slot_material_t  *m = g_project->_->materials->buffer[i];
		ui_node_canvas_t *c = ops_clone_canvas(m->canvas);
		for (i32 i = 0; i < c->nodes->length; ++i) {
			ui_node_t *n = c->nodes->buffer[i];
			export_arm_export_node(n, NULL);
		}
		any_array_push(mnodes, c);
	}

	g_config->tools = _tools;
	base_update_tools_nodes();

	ui_node_canvas_t_array_t *bnodes = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->brushes->length; ++i) {
		slot_brush_t     *b = g_project->_->brushes->buffer[i];
		ui_node_canvas_t *c = ops_clone_canvas(b->canvas);
		for (i32 i = 0; i < c->nodes->length; ++i) {
			ui_node_t *n = c->nodes->buffer[i];
			export_arm_export_node(n, NULL);
		}
		any_array_push(bnodes, c);
	}

	ui_node_canvas_t_array_t *mgroups = NULL;
	if (g_project->_->material_groups->length > 0) {
		mgroups = any_array_create_from_raw((void *[]){}, 0);
		for (i32 i = 0; i < g_project->_->material_groups->length; ++i) {
			node_group_t     *g = g_project->_->material_groups->buffer[i];
			ui_node_canvas_t *c = ops_clone_canvas(g->canvas);
			for (i32 i = 0; i < c->nodes->length; ++i) {
				ui_node_t *n = c->nodes->buffer[i];
				export_arm_export_node(n, NULL);
			}
			any_array_push(mgroups, c);
		}
	}

	material_data2_t_array_t *mdata2 = NULL;
	if (g_project->_->materials->length > 0) {
		mdata2 = any_array_create_from_raw((void *[]){}, 0);
		for (i32 i = 0; i < g_project->_->materials->length; ++i) {
			slot_material_t  *m = g_project->_->materials->buffer[i];
			material_data2_t *d = calloc(1, sizeof(material_data2_t));
			d->paint_base       = m->paint_base;
			d->paint_opac       = m->paint_opac;
			d->paint_occ        = m->paint_occ;
			d->paint_rough      = m->paint_rough;
			d->paint_met        = m->paint_met;
			d->paint_nor        = m->paint_nor;
			d->paint_height     = m->paint_height;
			d->paint_emis       = m->paint_emis;
			d->paint_subs       = m->paint_subs;
			any_array_push(mdata2, d);
		}
	}

	nodes_mesh_export_begin();
	sim_world_export_begin();

	mesh_data_t_array_t *md = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *p      = g_project->_->paint_objects->buffer[i];
		i32            source = ops_mesh_data_owner(p->data);
		any_array_push(md, source >= 0 && source < i ? export_arm_linked_mesh_data(p, source) : export_arm_named_mesh_data(p));
	}

	char           *relative_to   = string_equals(g_project->_->filepath, "") ? path : g_project->_->filepath;
	string_array_t *texture_files = export_arm_assets_to_files(relative_to, g_project->_->assets);
	string_array_t *font_files    = export_arm_fonts_to_files(relative_to, g_project->_->fonts);
	string_array_t *sound_files   = export_arm_sounds_to_files(relative_to, g_project->_->sounds);
	string_array_t *mesh_files    = export_arm_meshes_to_files(relative_to);

	i32 bits_pos = base_bits;
	i32 bpp      = bits_pos == TEXTURE_BITS_BITS8 ? 8 : 16;

	layer_data_t_array_t *ld = any_array_create_from_raw((void *[]){}, 0);
	export_arm_progress(0.1);
	i32                     layer_cnt  = g_project->_->layers->length;
	export_arm_layer_job_t *layer_jobs = calloc(layer_cnt > 0 ? layer_cnt * 4 : 1, sizeof(export_arm_layer_job_t));
	i32                     job_count  = 0;
	u32                     max_size   = 0;
	for (i32 i = 0; i < layer_cnt; ++i) {
		slot_layer_t *l       = g_project->_->layers->buffer[i];
		layer_data_t *d       = calloc(1, sizeof(layer_data_t));
		d->name               = l->name;
		d->res                = l->texpaint != NULL ? l->texpaint->width : g_project->_->layers->buffer[0]->texpaint->width;
		d->bpp                = bpp;
		d->uv_scale           = l->scale;
		d->uv_rot             = l->angle;
		d->uv_type            = l->uv_type;
		d->uv_map             = l->uv_map;
		d->decal_mat          = l->uv_type == UV_TYPE_PROJECT ? mat4_to_f32_array(l->decal_mat) : NULL;
		d->opacity_mask       = l->mask_opacity;
		d->fill_material      = l->fill_material != NULL ? array_index_of(g_project->_->materials, l->fill_material) : -1;
		d->object_mask        = l->object_mask;
		d->blending           = l->blending;
		d->parent             = l->parent != NULL ? array_index_of(g_project->_->layers, l->parent) : -1;
		d->visible            = l->visible;
		d->paint_base         = l->paint_base;
		d->paint_opac         = l->paint_opac;
		d->paint_occ          = l->paint_occ;
		d->paint_rough        = l->paint_rough;
		d->paint_met          = l->paint_met;
		d->paint_nor          = l->paint_nor;
		d->paint_nor_blend    = l->paint_nor_blend;
		d->paint_height       = l->paint_height;
		d->paint_height_blend = l->paint_height_blend;
		d->paint_emis         = l->paint_emis;
		d->paint_subs         = l->paint_subs;
		d->path_points        = l->path_points;
		d->path_points_world  = l->path_points_world;
		d->path_points_camera = l->path_points_camera;
		d->path_points_parent = l->path_points_parent;
		d->path_tool          = l->path_tool;
		d->path_curved        = l->path_curved;
		d->path_text          = l->path_text;
		d->path_material      = l->path_material != NULL ? array_index_of(g_project->_->materials, l->path_material) : -1;
		export_arm_push_layer_job(layer_jobs, &job_count, &max_size, l->texpaint, &d->texpaint);
		export_arm_push_layer_job(layer_jobs, &job_count, &max_size, l->texpaint_nor, &d->texpaint_nor);
		export_arm_push_layer_job(layer_jobs, &job_count, &max_size, l->texpaint_pack, &d->texpaint_pack);
		export_arm_push_layer_job(layer_jobs, &job_count, &max_size, l->texpaint_sculpt, &d->texpaint_sculpt);
		any_array_push(ld, d);
	}
	export_arm_encode_layer_textures(layer_jobs, job_count, max_size);
	free(layer_jobs);

	packed_asset_t_array_t *packed_assets = (g_project->packed_assets == NULL || g_project->packed_assets->length == 0) ? NULL : g_project->packed_assets;
#ifdef IRON_IOS
	bool same_drive = false;
#else
	bool same_drive = g_project->envmap != NULL ? char_at(relative_to, 0)[0] == char_at(g_project->envmap, 0)[0] : true;
#endif

	g_project->version                = string_copy(manifest_version_project);
	g_project->material_groups        = mgroups;
	g_project->material_datas         = mdata2;
	g_project->assets                 = texture_files;
	g_project->packed_assets          = packed_assets;
	g_project->swatches               = g_project->swatches;
	g_project->envmap                 = g_project->envmap != NULL ? (same_drive ? path_to_relative(relative_to, g_project->envmap) : g_project->envmap) : NULL;
	g_project->envmap_strength        = scene_world->strength;
	g_project->envmap_angle           = g_context->envmap_angle;
	g_project->envmap_blur            = g_context->show_envmap_blur;
	g_project->camera_world           = mat4_to_f32_array(scene_camera->base->transform->local);
	g_project->camera_origin          = vec3_to_f32_array(camera_origins[0]);
	g_project->camera_fov             = scene_camera->data->fov;
	g_project->camera_near            = scene_camera->data->near_plane;
	g_project->camera_far             = scene_camera->data->far_plane;
	g_project->camera_frustum_culling = scene_camera->data->frustum_culling;

	// g_project.mesh_datas = md; // TODO: fix GC ref
	if (g_project->mesh_datas == NULL) {
		g_project->mesh_datas = md;
	}
	else {
		g_project->mesh_datas->length = 0;
		for (i32 i = 0; i < md->length; ++i) {
			any_array_push(g_project->mesh_datas, md->buffer[i]);
		}
	}

	f32_array_t_array_t *mesh_transforms = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *p  = g_project->_->paint_objects->buffer[i];
		f32_array_t   *ar = f32_array_create_from_raw(p->base->transform->local.m, 16);
		any_array_push(mesh_transforms, ar);
	}
	g_project->mesh_transforms = mesh_transforms;
	g_project->metas           = export_arm_project_metas();
	ops_path_tool_export();

	// Source mesh bytes
	// Meshes with no skin data store an empty buffer
	g_project->rigs              = rig_export();
	buffer_t_array_t *mesh_skins = any_array_create_from_raw((void *[]){}, 0);
	bool              has_skins  = false;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		buffer_t *blob = g_project->_->paint_objects->buffer[i]->data->_->skin_blob;
		any_array_push(mesh_skins, blob != NULL ? blob : buffer_create(0));
		has_skins = has_skins || blob != NULL;
	}
	g_project->mesh_skins = has_skins ? mesh_skins : NULL;

	if (g_project->mesh_materials != NULL) {
		g_project->mesh_materials = i32_array_create(g_project->_->paint_objects->length);
		for (i32 i = 0; i < g_project->mesh_materials->length; ++i) {
			g_project->mesh_materials->buffer[i] = tab_meshes_get_override(g_project->_->paint_objects->buffer[i]);
		}
	}

	bool has_parents = g_project->mesh_parents != NULL;
	if (!has_parents) {
		for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
			object_t *parent = g_project->_->paint_objects->buffer[i]->base->parent;
			if (parent != NULL && parent != _scene_root) {
				has_parents = true;
				break;
			}
		}
	}
	if (has_parents) {
		g_project->mesh_parents = i32_array_create(g_project->_->paint_objects->length);
		for (i32 i = 0; i < g_project->mesh_parents->length; ++i) {
			object_t *parent                   = g_project->_->paint_objects->buffer[i]->base->parent;
			g_project->mesh_parents->buffer[i] = -1; // No parent
			if (parent != NULL && parent != _scene_root) {
				for (i32 j = 0; j < g_project->mesh_parents->length; ++j) {
					if (g_project->_->paint_objects->buffer[j]->base == parent) {
						g_project->mesh_parents->buffer[i] = j;
						break;
					}
				}
			}
		}
	}

	if (g_project->mesh_physics_shapes != NULL) {
		g_project->mesh_physics_shapes = i32_array_create(g_project->_->paint_objects->length);
		g_project->mesh_physics_masses = f32_array_create(g_project->_->paint_objects->length);
		for (i32 i = 0; i < g_project->mesh_physics_shapes->length; ++i) {
			object_t *o                               = g_project->_->paint_objects->buffer[i]->base;
			g_project->mesh_physics_shapes->buffer[i] = ops_physics_get_shape(o); // -1 = no physics
			g_project->mesh_physics_masses->buffer[i] = ops_physics_get_mass(o);
		}
	}

	g_project->material_nodes = mnodes;
	g_project->brush_nodes    = bnodes;
	g_project->layer_datas    = ld;
	g_project->font_assets    = font_files;
	g_project->sound_assets   = sound_files;
	g_project->mesh_assets    = mesh_files;

	tab_stages_init();
	stage_t *stage = tab_stages_get_stage();
	if (stage != NULL) {
		for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
			object_t *o = g_project->_->paint_objects->buffer[i]->base;
			if (string_array_index_of(stage->objects, o->name) >= 0) {
				tab_stages_set_hidden(stage, o->name, !o->visible);
			}
		}
	}

	tab_timeline_export(g_project);

	g_project->is_bgra = false;

	bool pack_assets = g_context->pack_assets_on_save;
#ifdef IRON_WASM
	pack_assets = true;
#endif
	export_arm_progress(0.7);
	if (pack_assets) { // Pack textures and sounds
		export_arm_pack_assets(g_project, g_project->_->assets);
		export_arm_pack_sounds(g_project, g_project->_->sounds);
	}

	export_arm_progress(0.8);
	buffer_t *buffer = ops_encode_project(g_project);
	array_delete(g_project->metas);
	g_project->metas = NULL;
	nodes_mesh_export_end();
	sim_world_export_end();

	for (i32 i = 0; i < ld->length; ++i) {
		layer_data_t *d = ld->buffer[i];
		export_arm_free_buffer(d->texpaint);
		export_arm_free_buffer(d->texpaint_nor);
		export_arm_free_buffer(d->texpaint_pack);
		export_arm_free_buffer(d->texpaint_sculpt);
		if (d->decal_mat != NULL) {
			array_free(d->decal_mat);
			free(d->decal_mat);
		}
		free(d);
	}
	array_free(ld);
	free(ld);
	g_project->layer_datas = NULL;
	tab_timeline_export_free(g_project);
	tab_timeline_finish_save();
	return buffer;
}

void export_arm_run_project(char *path) {
	export_arm_show_progress = true;
	buffer_t *buffer         = export_arm_encode_project(path);
	export_arm_progress(0.9);
	iron_file_save_bytes(path, buffer, buffer->length + 1);
	array_free(buffer);
	free(buffer);
	export_arm_progress(1.0);
	export_arm_show_progress = false;
	base_redraw_ui();

#if defined(IRON_ANDROID) || defined(IRON_IOS) || defined(IRON_WASM)
#ifdef IRON_WASM
	if (box_projects_is_cloud_path(path)) { // Icons are shown in the cloud projects box only
#else
	{
#endif
		render_target_t *rt        = any_map_get(render_path_render_targets, "buf");
		gpu_texture_t   *tex       = rt->_image;
		gpu_texture_t   *mesh_icon = gpu_create_render_target(256, 256, GPU_TEXTURE_FORMAT_RGBA32);
		f32              r         = sys_w() / (float)sys_h();
		draw_begin(mesh_icon, false, 0);
		draw_scaled_image(tex, -(256 * r - 256) / 2.0, 0, 256 * r, 256);
		draw_end();

		buffer_t   *mesh_icon_pixels = gpu_get_texture_pixels(mesh_icon);
		u8_array_t *u8a              = mesh_icon_pixels;
		for (i32 i = 0; i < 256 * 256 * 4; ++i) {
			u8a->buffer[i] = math_floor(math_pow(u8a->buffer[i] / 255.0, 1.0 / 2.2) * 255);
		}
		iron_write_png(string("%s_icon.png", substring(path, 0, string_length(path) - 4)), mesh_icon_pixels, 256, 256, 0);
		gpu_delete_texture(mesh_icon);
	}
#endif

	if (!string_equals(path, g_project->_->filepath)) {
		return;
	}

	// Save to recent
#ifdef IRON_IOS
	char *recent_path = substring(path, string_last_index_of(path, "/") + 1, string_length(path));
#else
	char *recent_path = path;
#endif

#ifdef IRON_WINDOWS
	recent_path = string_copy(string_replace_all(recent_path, "\\", "/"));
#endif
	string_array_t *recent = g_config->recent_projects;
	string_array_remove(recent, recent_path);
	array_insert(recent, 0, recent_path);
	config_save();

	console_info(tr("Project saved"));
}

packed_asset_t_array_t *export_arm_get_packed_assets(char *project_path, string_array_t *texture_files) {
	packed_asset_t_array_t *packed_assets = NULL;
	if (g_project->packed_assets != NULL) {
		for (i32 i = 0; i < g_project->packed_assets->length; ++i) {
			packed_asset_t *pa = g_project->packed_assets->buffer[i];
#ifdef IRON_IOS
			bool same_drive = false;
#else
			bool same_drive = char_at(project_path, 0)[0] == char_at(pa->name, 0)[0];
#endif
			// Convert path from absolute to relative
			pa->name = same_drive ? path_to_relative(project_path, pa->name) : pa->name;
			for (i32 i = 0; i < texture_files->length; ++i) {
				char *tf = texture_files->buffer[i];
				if (string_equals(pa->name, tf)) {
					if (packed_assets == NULL) {
						packed_assets = any_array_create_from_raw((void *[]){}, 0);
					}
					any_array_push(packed_assets, pa);
					break;
				}
			}
		}
	}
	return packed_assets;
}

static meta_t_array_t *export_arm_metas(asset_t_array_t *assets, meta_category_t category, meta_t *item) {
	meta_t_array_t *metas = any_array_create(0);
	for (i32 i = 0; i < assets->length; ++i) {
		export_arm_add_meta(metas, assets->buffer[i]->meta, META_CATEGORY_TEXTURE, i);
	}
	export_arm_add_meta(metas, item, category, 0);
	return metas;
}

void export_arm_run_material(char *path) {
	export_arm_material(g_context->material, path);
}

void export_arm_material(slot_material_t *m, char *path) {
	if (!ends_with(path, ".arm")) {
		path = string("%s.arm", path);
	}
	ui_node_canvas_t_array_t *mnodes  = any_array_create_from_raw((void *[]){}, 0);
	ui_node_canvas_t_array_t *mgroups = NULL;
	ui_node_canvas_t         *c       = ops_clone_canvas(m->canvas);
	asset_t_array_t          *assets  = any_array_create_from_raw((void *[]){}, 0);
	if (ui_nodes_has_group(c)) {
		mgroups = any_array_create_from_raw((void *[]){}, 0);
		ui_nodes_traverse_group(mgroups, c);
		for (i32 i = 0; i < mgroups->length; ++i) {
			ui_node_canvas_t *gc = mgroups->buffer[i];
			for (i32 i = 0; i < gc->nodes->length; ++i) {
				ui_node_t *n = gc->nodes->buffer[i];
				export_arm_export_node(n, assets);
			}
		}
	}
	for (i32 i = 0; i < c->nodes->length; ++i) {
		ui_node_t *n = c->nodes->buffer[i];
		export_arm_export_node(n, assets);
	}
	any_array_push(mnodes, c);

	string_array_t         *texture_files = export_arm_assets_to_files(path, assets);
	packed_asset_t_array_t *packed_assets = NULL;
	if (!g_context->pack_assets_on_export) {
		packed_assets = export_arm_get_packed_assets(path, texture_files);
	}

	buffer_t         *buf    = lz4_encode(gpu_get_texture_pixels(m->image));
	buffer_t_array_t *micons = any_array_create_from_raw(
	    (void *[]){
	        buf,
	    },
	    1);

	material_data2_t_array_t *mdata2 = any_array_create_from_raw((void *[]){}, 0);
	material_data2_t         *md2    = calloc(1, sizeof(material_data2_t));
	md2->paint_base                  = m->paint_base;
	md2->paint_opac                  = m->paint_opac;
	md2->paint_occ                   = m->paint_occ;
	md2->paint_rough                 = m->paint_rough;
	md2->paint_met                   = m->paint_met;
	md2->paint_nor                   = m->paint_nor;
	md2->paint_height                = m->paint_height;
	md2->paint_emis                  = m->paint_emis;
	md2->paint_subs                  = m->paint_subs;
	any_array_push(mdata2, md2);

	project_t *raw       = calloc(1, sizeof(project_t));
	raw->version         = manifest_version_project;
	raw->material_nodes  = mnodes;
	raw->material_groups = mgroups;
	raw->material_icons  = micons;
	raw->material_datas  = mdata2;
	raw->assets          = texture_files;
	raw->packed_assets   = packed_assets;
	raw->metas           = export_arm_metas(assets, META_CATEGORY_MATERIAL, m->meta);

	if (g_context->write_icon_on_export) { // Separate icon files
		buffer_t *buf = buffer_half_to_u8(gpu_get_texture_pixels(m->image));
		iron_write_png(string("%s_icon.png", substring(path, 0, string_length(path) - 4)), buf, m->image->width, m->image->height, 0);
		iron_write_jpg(string("%s_icon.jpg", substring(path, 0, string_length(path) - 4)), buf, m->image->width, m->image->height, 0, 50);
	}

	if (g_context->pack_assets_on_export) { // Pack textures
		export_arm_pack_assets(raw, assets);
	}

	buffer_t *buffer = ops_encode_project(raw);
	iron_file_save_bytes(path, buffer, buffer->length + 1);
	array_free(buffer);
	free(buffer);
}

void export_arm_run_brush(char *path) {
	export_arm_brush(g_context->brush, path);
}

void export_arm_brush(slot_brush_t *b, char *path) {
	if (!ends_with(path, ".arm")) {
		path = string("%s.arm", path);
	}
	ui_node_canvas_t_array_t *bnodes = any_array_create_from_raw((void *[]){}, 0);
	ui_node_canvas_t         *c      = ops_clone_canvas(b->canvas);
	asset_t_array_t          *assets = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < c->nodes->length; ++i) {
		ui_node_t *n = c->nodes->buffer[i];
		export_arm_export_node(n, assets);
	}
	any_array_push(bnodes, c);

	string_array_t         *texture_files = export_arm_assets_to_files(path, assets);
	packed_asset_t_array_t *packed_assets = NULL;
	if (!g_context->pack_assets_on_export) {
		packed_assets = export_arm_get_packed_assets(path, texture_files);
	}

	buffer_t         *buf    = lz4_encode(gpu_get_texture_pixels(b->image));
	buffer_t_array_t *bicons = any_array_create_from_raw(
	    (void *[]){
	        buf,
	    },
	    1);

	project_t *raw     = calloc(1, sizeof(project_t));
	raw->version       = manifest_version_project;
	raw->brush_nodes   = bnodes;
	raw->brush_icons   = bicons;
	raw->assets        = texture_files;
	raw->packed_assets = packed_assets;
	raw->metas         = export_arm_metas(assets, META_CATEGORY_BRUSH, b->meta);

	if (g_context->write_icon_on_export) { // Separate icon files
		buffer_t *buf = gpu_get_texture_pixels(b->image);
		iron_write_png(string("%s_icon.png", substring(path, 0, string_length(path) - 4)), buf, b->image->width, b->image->height, 0);
		iron_write_jpg(string("%s_icon.jpg", substring(path, 0, string_length(path) - 4)), buf, b->image->width, b->image->height, 0, 50);
	}

	if (g_context->pack_assets_on_export) { // Pack textures
		export_arm_pack_assets(raw, assets);
	}

	buffer_t *buffer = ops_encode_project(raw);
	iron_file_save_bytes(path, buffer, buffer->length + 1);
	array_free(buffer);
	free(buffer);
}

static buffer_t *export_arm_asset_bytes(char *file) {
	if (g_project->packed_assets != NULL) {
		for (i32 i = 0; i < g_project->packed_assets->length; ++i) {
			packed_asset_t *pa = g_project->packed_assets->buffer[i];
			if (string_equals(pa->name, file)) {
				return u8_array_create_from_array(pa->bytes);
			}
		}
	}
	return iron_load_blob(file);
}

void export_arm_pack_assets(project_t *raw, asset_t_array_t *assets) {
	if (raw->packed_assets == NULL) {
		raw->packed_assets = any_array_create_from_raw((void *[]){}, 0);
	}
	gpu_texture_t_array_t *temp_images = any_array_create_from_raw((void *[]){}, 0);
	for (i32 i = 0; i < assets->length; ++i) {
		char *file = assets->buffer[i]->file;
		if (project_packed_asset_exists(raw->packed_assets, file)) {
			continue;
		}
		char     *ext = path_ext(file);
		buffer_t *bytes;
		if (any_map_get(import_texture_importers, ext) != NULL) { // Script importer format, store as png
			gpu_texture_t *image = project_get_image(assets->buffer[i]);
			gpu_texture_t *temp  = gpu_create_render_target(image->width, image->height, GPU_TEXTURE_FORMAT_RGBA32);
			draw_begin(temp, false, 0);
			draw_image(image, 0, 0);
			draw_end();
			any_array_push(temp_images, temp);
			bytes = iron_encode_png(gpu_get_texture_pixels(temp), temp->width, temp->height, 0);
		}
		else {
			bytes = export_arm_asset_bytes(file);
			if (bytes == NULL) {
				console_error(string("%s %s", strings_could_not_locate_texture(), file));
				continue;
			}
		}
		packed_asset_t *pa = calloc(1, sizeof(packed_asset_t));
		pa->name           = file;
		pa->bytes          = bytes;
		any_array_push(raw->packed_assets, pa);
	}

	for (i32 i = 0; i < temp_images->length; ++i) {
		gpu_texture_t *image = temp_images->buffer[i];
		gpu_delete_texture(image);
	}
}

void export_arm_pack_sounds(project_t *raw, slot_sound_t_array_t *sounds) {
	if (raw->packed_assets == NULL) {
		raw->packed_assets = any_array_create_from_raw((void *[]){}, 0);
	}
	for (i32 i = 0; i < sounds->length; ++i) {
		slot_sound_t *s = sounds->buffer[i];
		if (project_packed_asset_exists(raw->packed_assets, s->file)) {
			continue;
		}
		buffer_t *bytes = iron_load_blob(s->file);
		if (bytes == NULL) {
			continue;
		}
		packed_asset_t *pa = calloc(1, sizeof(packed_asset_t));
		pa->name           = s->file;
		pa->bytes          = bytes;
		any_array_push(raw->packed_assets, pa);
	}
}

void export_arm_run_swatches(char *path) {
	if (!ends_with(path, ".arm")) {
		path = string("%s.arm", path);
	}
	project_t *raw   = calloc(1, sizeof(project_t));
	raw->version     = manifest_version_project;
	raw->swatches    = g_project->swatches;
	buffer_t *buffer = ops_encode_project(raw);
	iron_file_save_bytes(path, buffer, buffer->length + 1);
	array_free(buffer);
	free(buffer);
}
