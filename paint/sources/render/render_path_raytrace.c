
#include "../global.h"

f32 render_path_raytrace_uv_scale = 1.0;

#define OVERRIDE_MAX 64

static mesh_data_t   *render_path_raytrace_override_data[OVERRIDE_MAX];
static i32            render_path_raytrace_override_material[OVERRIDE_MAX];
static bool           render_path_raytrace_override_shared[OVERRIDE_MAX]; // atlas_uv material deduplicated across meshes
static bool           render_path_raytrace_override_dirty[OVERRIDE_MAX];
static u32            render_path_raytrace_override_topology[OVERRIDE_MAX]; // Index buffer version
static bool           render_path_raytrace_override_const[OVERRIDE_MAX][3];
static u8             render_path_raytrace_override_const_rgba[OVERRIDE_MAX][3][4];
static gpu_texture_t *render_path_raytrace_override_const_tex[OVERRIDE_MAX][3];
static bool           render_path_raytrace_override_has_rt[OVERRIDE_MAX][3];
static bool           render_path_raytrace_override_scratch_alloc[3];
static i32            render_path_raytrace_override_count  = 0;
static char          *render_path_raytrace_override_format = NULL;
static i32            render_path_raytrace_override_width  = 0;
static i32            render_path_raytrace_override_height = 0;

#define ENV_CDF_W 256
#define ENV_CDF_H 128
#define ENV_CDF_N (ENV_CDF_W * ENV_CDF_H)

gpu_texture_t *render_path_raytrace_env_cdf      = NULL;
static char   *render_path_raytrace_env_cdf_file = NULL;

static u32 render_path_raytrace_grain_mask   = 0; // Geometries rendered as grains, bit per geometry index
static u32 render_path_raytrace_volume_mask  = 0; // Geometries of smoke and fire, holding the grid and sparks
static u32 render_path_raytrace_volume_list  = 0; // Their geometry indices, 5 bits each
static i32 render_path_raytrace_volume_count = 0;
#define VOLUME_MAX 4

// Geometry index as the backend assigns it, one per distinct vertex buffer
#define GRAIN_GEOMETRY_MAX 22 // Mask bits that stay exact in the float constant next to the env sampling bit
static gpu_buffer_t *render_path_raytrace_geometry_vb[GRAIN_GEOMETRY_MAX];
static i32           render_path_raytrace_geometry_count = 0;

static i32 render_path_raytrace_geometry_index(gpu_buffer_t *vb) {
	for (i32 i = 0; i < render_path_raytrace_geometry_count; ++i) {
		if (render_path_raytrace_geometry_vb[i] == vb) {
			return i;
		}
	}
	if (render_path_raytrace_geometry_count == GRAIN_GEOMETRY_MAX) {
		return -1;
	}
	render_path_raytrace_geometry_vb[render_path_raytrace_geometry_count] = vb;
	return render_path_raytrace_geometry_count++;
}

float render_path_raytrace_half_to_float(uint16_t h) {
	uint32_t sign = (uint32_t)(h >> 15) << 31;
	uint32_t exp  = (h >> 10) & 0x1f;
	uint32_t man  = h & 0x3ff;
	uint32_t bits;
	if (exp == 0) {
		if (man == 0) {
			bits = sign;
		}
		else {
			exp = 127 - 15 + 1;
			while ((man & 0x400) == 0) {
				man <<= 1;
				exp--;
			}
			man &= 0x3ff;
			bits = sign | (exp << 23) | (man << 13);
		}
	}
	else if (exp == 31) {
		bits = sign | 0x7f800000u | (man << 13);
	}
	else {
		bits = sign | ((exp + 127 - 15) << 23) | (man << 13);
	}
	float f;
	memcpy(&f, &bits, sizeof(f));
	return f;
}

static void render_path_raytrace_env_luma_pixels(uint8_t *px, int32_t w, int32_t h, bool f16, float *out) {
	int bpp = f16 ? 8 : 4;
	for (int cy = 0; cy < ENV_CDF_H; ++cy) {
		int y0 = cy * h / ENV_CDF_H;
		int y1 = (cy + 1) * h / ENV_CDF_H;
		if (y1 <= y0) {
			y1 = y0 + 1;
		}
		float sin_theta = (float)sin(3.14159265358979 * ((double)cy + 0.5) / ENV_CDF_H);
		for (int cx = 0; cx < ENV_CDF_W; ++cx) {
			int x0 = cx * w / ENV_CDF_W;
			int x1 = (cx + 1) * w / ENV_CDF_W;
			if (x1 <= x0) {
				x1 = x0 + 1;
			}
			double sum = 0.0;
			int    n   = 0;
			for (int y = y0; y < y1 && y < h; ++y) {
				for (int x = x0; x < x1 && x < w; ++x) {
					size_t o = ((size_t)y * w + x) * bpp;
					float  r, g, b;
					if (f16) {
						uint16_t *p = (uint16_t *)(px + o);
						r           = render_path_raytrace_half_to_float(p[0]);
						g           = render_path_raytrace_half_to_float(p[1]);
						b           = render_path_raytrace_half_to_float(p[2]);
					}
					else {
						r = px[o + 0] / 255.0f;
						g = px[o + 1] / 255.0f;
						b = px[o + 2] / 255.0f;
					}
					sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
					++n;
				}
			}
			out[cy * ENV_CDF_W + cx] = n > 0 ? (float)(sum / n) * sin_theta : 0.0f;
		}
	}
}

static float *render_path_raytrace_env_imported_weight = NULL;
static char  *render_path_raytrace_env_imported_file   = NULL;

void render_path_raytrace_set_env_pixels(char *file, buffer_t *pixels, i32 w, i32 h) {
	if (render_path_raytrace_env_imported_weight == NULL) {
		render_path_raytrace_env_imported_weight = malloc(sizeof(float) * ENV_CDF_N);
		if (render_path_raytrace_env_imported_weight == NULL) {
			return;
		}
	}
	render_path_raytrace_env_luma_pixels(pixels->buffer, w, h, true, render_path_raytrace_env_imported_weight);
	free(render_path_raytrace_env_imported_file);
	render_path_raytrace_env_imported_file = strdup(file);
	free(render_path_raytrace_env_cdf_file);
	render_path_raytrace_env_cdf_file = NULL;
}

static bool render_path_raytrace_env_luma(char *file, float *out) {
	if (render_path_raytrace_env_imported_file != NULL && strcmp(render_path_raytrace_env_imported_file, file) == 0) {
		memcpy(out, render_path_raytrace_env_imported_weight, sizeof(float) * ENV_CDF_N);
		return true;
	}
	if (util_render_is_default_envmap(file)) {
		buffer_t *pixels = util_render_default_envmap_pixels();
		if (pixels == NULL) {
			return false;
		}
		i32 w = util_render_default_envmap_w;
		render_path_raytrace_env_luma_pixels(pixels->buffer, w, w / 2, true, out);
		return true;
	}
	buffer_t *blob = iron_load_blob(data_resolve_path(file));
	if (blob == NULL) {
		return false;
	}
	int32_t  w    = iron_read_s32le(blob->buffer);
	int32_t  h    = iron_read_s32le(blob->buffer + 4);
	bool     f16  = blob->buffer[11] == 'F';
	int      bpp  = f16 ? 8 : 4;
	size_t   size = (size_t)w * h * bpp;
	uint8_t *px   = malloc(size);
	if (px == NULL) {
		iron_delete_blob(blob);
		return false;
	}
	int decoded = LZ4_decompress_safe((char *)blob->buffer + 12, (char *)px, blob->length - 12, (int)size);
	iron_delete_blob(blob);
	if (decoded != (int)size) {
		free(px);
		return false;
	}
	render_path_raytrace_env_luma_pixels(px, w, h, f16, out);
	free(px);
	return true;
}

static void render_path_raytrace_build_env_cdf(char *file) {
	if (render_path_raytrace_env_cdf_file != NULL && strcmp(render_path_raytrace_env_cdf_file, file) == 0) {
		return;
	}

	float *weight = malloc(sizeof(float) * ENV_CDF_N);
	if (weight == NULL) {
		return;
	}
	if (!render_path_raytrace_env_luma(file, weight)) {
		free(weight);
		return;
	}

	double total = 0.0;
	for (int i = 0; i < ENV_CDF_N; ++i) {
		total += weight[i];
	}
	if (total <= 0.0) {
		free(weight);
		return;
	}

	float *prob  = malloc(sizeof(float) * ENV_CDF_N);
	int   *alias = malloc(sizeof(int) * ENV_CDF_N);
	int   *stack = malloc(sizeof(int) * ENV_CDF_N);
	float *pdf   = malloc(sizeof(float) * ENV_CDF_N);
	if (prob == NULL || alias == NULL || stack == NULL || pdf == NULL) {
		free(weight);
		free(prob);
		free(alias);
		free(stack);
		free(pdf);
		return;
	}

	for (int i = 0; i < ENV_CDF_N; ++i) {
		double p = weight[i] / total;
		pdf[i]   = (float)(p * ENV_CDF_N);
		prob[i]  = (float)(p * ENV_CDF_N);
		alias[i] = i;
	}

	int small_top = 0;
	int large_top = ENV_CDF_N;
	for (int i = 0; i < ENV_CDF_N; ++i) {
		if (prob[i] < 1.0f) {
			stack[small_top++] = i;
		}
		else {
			stack[--large_top] = i;
		}
	}
	while (small_top > 0 && large_top < ENV_CDF_N) {
		int s    = stack[--small_top];
		int l    = stack[large_top++];
		alias[s] = l;
		prob[l]  = (prob[l] + prob[s]) - 1.0f;
		if (prob[l] < 1.0f) {
			stack[small_top++] = l;
		}
		else {
			stack[--large_top] = l;
		}
	}
	while (large_top < ENV_CDF_N) {
		prob[stack[large_top++]] = 1.0f;
	}
	while (small_top > 0) {
		prob[stack[--small_top]] = 1.0f;
	}

	float *data = malloc(sizeof(float) * 4 * ENV_CDF_N);
	if (data != NULL) {
		for (int i = 0; i < ENV_CDF_N; ++i) {
			data[i * 4 + 0] = prob[i];
			data[i * 4 + 1] = (float)alias[i];
			data[i * 4 + 2] = pdf[i];
			data[i * 4 + 3] = pdf[alias[i]];
		}
		if (render_path_raytrace_env_cdf == NULL) {
			render_path_raytrace_env_cdf         = malloc(sizeof(gpu_texture_t));
			render_path_raytrace_env_cdf->buffer = NULL;
		}
		else {
			gpu_texture_destroy(render_path_raytrace_env_cdf);
		}
		gpu_texture_init_from_bytes(render_path_raytrace_env_cdf, data, ENV_CDF_W, ENV_CDF_H, GPU_TEXTURE_FORMAT_RGBA128, false);
		free(data);

		free(render_path_raytrace_env_cdf_file);
		render_path_raytrace_env_cdf_file = string_copy(file);
	}

	free(weight);
	free(prob);
	free(alias);
	free(stack);
	free(pdf);
}

gpu_texture_t *render_path_raytrace_update_env_cdf() {
	if (scene_world == NULL || scene_world->envmap == NULL) {
		return NULL;
	}
	render_path_raytrace_build_env_cdf(scene_world->envmap);
	if (render_path_raytrace_env_cdf_file == NULL || strcmp(render_path_raytrace_env_cdf_file, scene_world->envmap) != 0) {
		return NULL;
	}
	return render_path_raytrace_env_cdf;
}

void render_path_raytrace_init() {}

static bool render_path_raytrace_sculpt_visible() {
	for (i32 i = 0; i < g_project->_->layers->length; ++i) {
		slot_layer_t *l = g_project->_->layers->buffer[i];
		if (l->texpaint_sculpt != NULL && slot_layer_is_visible(l)) {
			return true;
		}
	}
	return false;
}

static u8 render_path_raytrace_f32_to_u8(f32 v) {
	if (v < 0.0f) {
		v = 0.0f;
	}
	else if (v > 1.0f) {
		v = 1.0f;
	}
	return (u8)(v * 255.0f + 0.5f);
}

static bool render_path_raytrace_material_is_atlas_uv(i32 mat) {
	if (mat < 0 || mat >= g_project->_->materials->length) {
		return false;
	}
	slot_material_t *m = g_project->_->materials->buffer[mat];
	if (m == NULL || m->data == NULL || m->data->contexts == NULL || m->data->contexts->length <= 1) {
		return false;
	}
	shader_context_t *scon = m->data->contexts->buffer[1];
	return scon != NULL && string_equals(scon->name, "atlas_uv");
}

static ui_node_t *render_path_raytrace_material_output_node(slot_material_t *m) {
	if (m == NULL || m->canvas == NULL || m->canvas->nodes == NULL) {
		return NULL;
	}
	for (i32 i = 0; i < m->canvas->nodes->length; ++i) {
		ui_node_t *n = m->canvas->nodes->buffer[i];
		if (string_equals(n->type, "OUTPUT_MATERIAL_PBR") && n->inputs != NULL && n->inputs->length >= 9) {
			return n;
		}
	}
	return NULL;
}

static bool render_path_raytrace_material_has_matid(slot_material_t *m) {
	ui_node_t *out = render_path_raytrace_material_output_node(m);
	if (out == NULL) {
		return true;
	}
	bool linked_emis = false;
	bool linked_subs = false;
	for (i32 l = 0; m->canvas->links != NULL && l < m->canvas->links->length; ++l) {
		ui_node_link_t *link = m->canvas->links->buffer[l];
		if (link->to_id == out->id) {
			if (link->to_socket == 6) {
				linked_emis = true;
			}
			else if (link->to_socket == 8) {
				linked_subs = true;
			}
		}
	}
	ui_node_socket_t *s_emis = out->inputs->buffer[6];
	ui_node_socket_t *s_subs = out->inputs->buffer[8];
	f32               emis   = s_emis->default_value->buffer[0];
	f32               subs   = s_subs->default_value->buffer[0];
	if (m->paint_emis && (linked_emis || emis > 0.0f)) {
		return true;
	}
	if (m->paint_subs && (linked_subs || subs > 0.0f)) {
		return true;
	}
	return false;
}

// Checks whether any visible geometry in the scene may carry emission or subsurface (matid % 3 != 0)
static bool render_path_raytrace_scene_has_matid() {
	bool uses_painted_layers = false;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *po = g_project->_->paint_objects->buffer[i];
		if (!po->base->visible && !mesh_scatter_uses(po)) {
			continue;
		}
		i32 mat = tab_meshes_get_linked_override(po);
		if (mat >= 0 && mat < g_project->_->materials->length) {
			if (render_path_raytrace_material_has_matid(g_project->_->materials->buffer[mat])) {
				return true;
			}
		}
		else {
			uses_painted_layers = true;
		}
	}
	if (uses_painted_layers) {
		if (make_material_emis_used || make_material_subs_used) {
			return true;
		}
		bool has_paint_layer = false;
		for (i32 i = 0; i < g_project->_->layers->length; ++i) {
			slot_layer_t *l = g_project->_->layers->buffer[i];
			if (!slot_layer_is_visible(l) || slot_layer_is_mask(l) || slot_layer_is_group(l)) {
				continue;
			}
			if (l->fill_material != NULL) {
				if (render_path_raytrace_material_has_matid(l->fill_material)) {
					return true;
				}
			}
			else {
				has_paint_layer = true;
			}
		}
		if (has_paint_layer) {
			for (i32 i = 0; i < g_project->_->materials->length; ++i) {
				if (render_path_raytrace_material_has_matid(g_project->_->materials->buffer[i])) {
					return true;
				}
			}
		}
	}
	return false;
}

// Determines which override output channels (0=base/opac, 1=nor/matid, 2=occ/rough/met) are constant 1x1 values
static void render_path_raytrace_analyze_override(i32 mat_index, bool is_const[3], u8 rgba[3][4]) {
	is_const[0] = false;
	is_const[1] = false;
	is_const[2] = false;
	memset(rgba, 0, 12);
	if (mat_index < 0 || mat_index >= g_project->_->materials->length) {
		return;
	}
	slot_material_t *m   = g_project->_->materials->buffer[mat_index];
	ui_node_t       *out = render_path_raytrace_material_output_node(m);
	if (out == NULL) {
		return;
	}
	bool linked[9] = {false, false, false, false, false, false, false, false, false};
	for (i32 l = 0; m->canvas->links != NULL && l < m->canvas->links->length; ++l) {
		ui_node_link_t *link = m->canvas->links->buffer[l];
		if (link->to_id == out->id && link->to_socket >= 0 && link->to_socket < 9) {
			linked[link->to_socket] = true;
		}
	}
	ui_node_socket_t *s_base  = out->inputs->buffer[0];
	ui_node_socket_t *s_opac  = out->inputs->buffer[1];
	ui_node_socket_t *s_occ   = out->inputs->buffer[2];
	ui_node_socket_t *s_rough = out->inputs->buffer[3];
	ui_node_socket_t *s_met   = out->inputs->buffer[4];
	ui_node_socket_t *s_nor   = out->inputs->buffer[5];
	ui_node_socket_t *s_emis  = out->inputs->buffer[6];
	ui_node_socket_t *s_subs  = out->inputs->buffer[8];

	// Opacity < 1 or linked blends sample_undo / may discard fragments, keep full raster bake
	if (linked[1] || s_opac->default_value->buffer[0] < 1.0f) {
		return;
	}

	if (!linked[0] && m->paint_base && m->paint_opac) {
		is_const[0] = true;
		rgba[0][0]  = render_path_raytrace_f32_to_u8(s_base->default_value->buffer[0]);
		rgba[0][1]  = render_path_raytrace_f32_to_u8(s_base->default_value->buffer[1]);
		rgba[0][2]  = render_path_raytrace_f32_to_u8(s_base->default_value->buffer[2]);
		rgba[0][3]  = 255;
	}

	if (!linked[5] && (!m->paint_emis || !linked[6]) && (!m->paint_subs || !linked[8]) && m->paint_nor) {
		is_const[1]   = true;
		rgba[1][0]    = render_path_raytrace_f32_to_u8(s_nor->default_value->buffer[0]);
		rgba[1][1]    = render_path_raytrace_f32_to_u8(s_nor->default_value->buffer[1]);
		rgba[1][2]    = render_path_raytrace_f32_to_u8(s_nor->default_value->buffer[2]);
		i32 matid     = m->id * 3;
		f32 emis      = s_emis->default_value->buffer[0];
		f32 subs      = s_subs->default_value->buffer[0];
		if (m->paint_emis && emis > 0.0f) {
			matid += 1;
		}
		else if (m->paint_subs && subs > 0.0f) {
			matid += 2;
		}
		if (matid > 255) {
			matid = 255;
		}
		rgba[1][3] = (u8)matid;
	}

	if (!linked[2] && !linked[3] && !linked[4] && m->paint_occ && m->paint_rough && m->paint_met) {
		is_const[2] = true;
		rgba[2][0]  = render_path_raytrace_f32_to_u8(s_occ->default_value->buffer[0]);
		rgba[2][1]  = render_path_raytrace_f32_to_u8(s_rough->default_value->buffer[0]);
		rgba[2][2]  = render_path_raytrace_f32_to_u8(s_met->default_value->buffer[0]);
		rgba[2][3]  = 0;
	}
}

static i32 render_path_raytrace_override_slot(mesh_data_t *data) {
	for (i32 i = 0; i < render_path_raytrace_override_count; ++i) {
		if (render_path_raytrace_override_data[i] == data) {
			return i;
		}
	}
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *po = g_project->_->paint_objects->buffer[i];
		if (po->data == data) {
			i32 mat = tab_meshes_get_linked_override(po);
			if (mat >= 0) {
				for (i32 j = 0; j < render_path_raytrace_override_count; ++j) {
					if (render_path_raytrace_override_shared[j] && render_path_raytrace_override_material[j] == mat) {
						return j;
					}
				}
			}
			break;
		}
	}
	return -1;
}

static char *render_path_raytrace_override_target(i32 slot, char channel) {
	return string_tmp("raytrace_override%d_%c", slot, channel);
}

static char *render_path_raytrace_override_scratch_target(char channel) {
	return string_tmp("raytrace_override_scratch_%c", channel);
}

static bool render_path_raytrace_override_targets(i32 count, bool slot_const[OVERRIDE_MAX][3], u8 slot_rgba[OVERRIDE_MAX][3][4]) {
	if (count == 0) {
		return false;
	}
	char *format    = base_bits == TEXTURE_BITS_BITS8 ? "RGBA32" : "RGBA64";
	i32   width     = config_get_texture_res_x();
	i32   height    = config_get_texture_res_y();
	bool  recreated = false;
	if (render_path_raytrace_override_format != NULL && (!string_equals(render_path_raytrace_override_format, format) ||
	                                                     render_path_raytrace_override_width != width || render_path_raytrace_override_height != height)) {
		const char ch[3] = {'a', 'b', 'c'};
		for (i32 i = 0; i < OVERRIDE_MAX; ++i) {
			for (i32 k = 0; k < 3; ++k) {
				if (render_path_raytrace_override_has_rt[i][k]) {
					char            *name = render_path_raytrace_override_target(i, ch[k]);
					render_target_t *rt   = any_map_get(render_path_render_targets, name);
					if (rt != NULL) {
						gpu_delete_texture(rt->_image);
						map_delete(render_path_render_targets, name);
					}
					render_path_raytrace_override_has_rt[i][k] = false;
				}
			}
		}
		for (i32 k = 0; k < 3; ++k) {
			if (render_path_raytrace_override_scratch_alloc[k]) {
				char            *name = render_path_raytrace_override_scratch_target(ch[k]);
				render_target_t *rt   = any_map_get(render_path_render_targets, name);
				if (rt != NULL) {
					gpu_delete_texture(rt->_image);
					map_delete(render_path_render_targets, name);
				}
				render_path_raytrace_override_scratch_alloc[k] = false;
			}
		}
		render_target_t *mask = any_map_get(render_path_render_targets, "raytrace_override_mask");
		if (mask != NULL) {
			gpu_delete_texture(mask->_image);
			map_delete(render_path_render_targets, "raytrace_override_mask");
		}
		render_target_t *depth = any_map_get(render_path_render_targets, "raytrace_override_depth");
		if (depth != NULL) {
			gpu_delete_texture(depth->_image);
			map_delete(render_path_render_targets, "raytrace_override_depth");
		}
		recreated = true;
	}
	render_path_raytrace_override_format = format;
	render_path_raytrace_override_width  = width;
	render_path_raytrace_override_height = height;

	const char ch[3]          = {'a', 'b', 'c'};
	bool       need_mask      = false;
	bool       need_scratch[3] = {false, false, false};

	for (i32 i = 0; i < count; ++i) {
		bool any_textured = !slot_const[i][0] || !slot_const[i][1] || !slot_const[i][2];
		if (any_textured) {
			need_mask = true;
		}
		for (i32 k = 0; k < 3; ++k) {
			if (slot_const[i][k]) {
				if (any_textured) {
					need_scratch[k] = true;
				}
				if (render_path_raytrace_override_const_tex[i][k] == NULL ||
				    memcmp(render_path_raytrace_override_const_rgba[i][k], slot_rgba[i][k], 4) != 0) {
					if (render_path_raytrace_override_const_tex[i][k] != NULL) {
						gpu_delete_texture(render_path_raytrace_override_const_tex[i][k]);
					}
					memcpy(render_path_raytrace_override_const_rgba[i][k], slot_rgba[i][k], 4);
					buffer_t b                                   = {.buffer = render_path_raytrace_override_const_rgba[i][k], .length = 4};
					render_path_raytrace_override_const_tex[i][k] = gpu_create_texture_from_bytes_raw(&b, 1, 1, GPU_TEXTURE_FORMAT_RGBA32);
				}
			}
			else if (!render_path_raytrace_override_has_rt[i][k]) {
				render_target_t *t = render_target_create();
				t->name            = string_copy(render_path_raytrace_override_target(i, ch[k]));
				t->width           = width;
				t->height          = height;
				t->format          = format;
				render_path_create_render_target(t);
				render_path_raytrace_override_has_rt[i][k] = true;
			}
			render_path_raytrace_override_const[i][k] = slot_const[i][k];
		}
	}

	if (need_mask && any_map_get(render_path_render_targets, "raytrace_override_mask") == NULL) {
		render_target_t *t = render_target_create();
		t->name            = "raytrace_override_mask";
		t->width           = width;
		t->height          = height;
		t->format          = "R8";
		render_path_create_render_target(t);
	}
	for (i32 k = 0; k < 3; ++k) {
		if (need_scratch[k] && !render_path_raytrace_override_scratch_alloc[k]) {
			render_target_t *t = render_target_create();
			t->name            = string_copy(render_path_raytrace_override_scratch_target(ch[k]));
			t->width           = width;
			t->height          = height;
			t->format          = format;
			render_path_create_render_target(t);
			render_path_raytrace_override_scratch_alloc[k] = true;
		}
	}
	return recreated;
}

static gpu_texture_t *render_path_raytrace_override_texture(i32 slot, char channel) {
	i32 k = channel - 'a';
	if (k >= 0 && k < 3 && render_path_raytrace_override_const[slot][k]) {
		return render_path_raytrace_override_const_tex[slot][k];
	}
	render_target_t *rt = any_map_get(render_path_render_targets, render_path_raytrace_override_target(slot, channel));
	return rt->_image;
}

char *render_path_raytrace_override_depth(i32 width, i32 height) {
	render_target_t *rt = any_map_get(render_path_render_targets, "raytrace_override_depth");
	if (rt != NULL && (rt->width != width || rt->height != height)) {
		gpu_delete_texture(rt->_image);
		map_delete(render_path_render_targets, "raytrace_override_depth");
		rt = NULL;
	}
	if (rt == NULL) {
		render_target_t *t = render_target_create();
		t->name            = "raytrace_override_depth";
		t->width           = width;
		t->height          = height;
		t->format          = "D32";
		render_path_create_render_target(t);
	}
	return "raytrace_override_depth";
}

static shader_context_t *render_path_raytrace_override_scon(mesh_data_t *data) {
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if ((o->base->visible || mesh_scatter_uses(o)) && o->data == data && !make_material_is_default(o->material) && o->material->contexts->length > 1) {
			return o->material->contexts->buffer[1];
		}
	}
	return NULL;
}

static void render_path_raytrace_draw_override(i32 slot) {
	if (render_path_raytrace_override_const[slot][0] && render_path_raytrace_override_const[slot][1] && render_path_raytrace_override_const[slot][2]) {
		render_path_raytrace_override_dirty[slot] = false;
		return;
	}
	shader_context_t *scon = render_path_raytrace_override_scon(render_path_raytrace_override_data[slot]);
	if (scon == NULL) {
		render_path_raytrace_override_dirty[slot] = false;
		return;
	}
	bool            use_depth = scon->depth_attachment != NULL;
	char           *depth = use_depth ? render_path_raytrace_override_depth(render_path_raytrace_override_width, render_path_raytrace_override_height) : NULL;
	gpu_clear_t     clear = use_depth ? (GPU_CLEAR_COLOR | GPU_CLEAR_DEPTH) : GPU_CLEAR_COLOR;
	char           *ta    = render_path_raytrace_override_const[slot][0] ? render_path_raytrace_override_scratch_target('a')
	                                                                     : render_path_raytrace_override_target(slot, 'a');
	char           *tb    = render_path_raytrace_override_const[slot][1] ? render_path_raytrace_override_scratch_target('b')
	                                                                     : render_path_raytrace_override_target(slot, 'b');
	char           *tc    = render_path_raytrace_override_const[slot][2] ? render_path_raytrace_override_scratch_target('c')
	                                                                     : render_path_raytrace_override_target(slot, 'c');
	string_array_t *additional = any_array_create_from_raw(
	    (void *[]){
	        tb,
	        tc,
	        "raytrace_override_mask",
	    },
	    3);
	render_path_raytrace_override_pass = true;
	render_path_set_target(ta, additional, depth, clear, 0x00000000, 1.0);
	render_path_bind_target("main", "gbufferD");
	render_path_bind_target("texpaint_blend1", "paintmask");
	render_path_base_draw_overrides(render_path_raytrace_override_data[slot], use_depth);
	render_path_raytrace_override_pass = false;
	array_delete(additional);
	render_path_raytrace_override_dirty[slot] = false;
}

void render_path_raytrace_draw_overrides(bool all) {
	for (i32 i = 0; i < render_path_raytrace_override_count; ++i) {
		if (all || render_path_raytrace_override_dirty[i]) {
			render_path_raytrace_draw_override(i);
		}
	}
}

static void render_path_raytrace_update_overrides() {
	mesh_data_t *data[OVERRIDE_MAX];
	i32          material[OVERRIDE_MAX];
	bool         shared[OVERRIDE_MAX];
	bool         slot_const[OVERRIDE_MAX][3];
	u8           slot_rgba[OVERRIDE_MAX][3][4];
	i32          count = 0;
	for (i32 i = 0; i < g_project->_->paint_objects->length && count < OVERRIDE_MAX; ++i) {
		mesh_object_t *po  = g_project->_->paint_objects->buffer[i];
		i32            mat = tab_meshes_get_linked_override(po);
		if ((!po->base->visible && !mesh_scatter_uses(po)) || mat < 0) {
			continue;
		}
		bool is_shared = render_path_raytrace_material_is_atlas_uv(mat);
		bool seen      = false;
		for (i32 j = 0; j < count && !seen; ++j) {
			if (is_shared) {
				seen = shared[j] && material[j] == mat;
			}
			else {
				seen = !shared[j] && data[j] == po->data;
			}
		}
		if (!seen) {
			data[count]     = po->data;
			material[count] = mat;
			shared[count]   = is_shared;
			render_path_raytrace_analyze_override(mat, slot_const[count], slot_rgba[count]);
			count++;
		}
	}
	bool prev_const[OVERRIDE_MAX][3];
	memcpy(prev_const, render_path_raytrace_override_const, sizeof(prev_const));
	bool recreated = render_path_raytrace_override_targets(count, slot_const, slot_rgba);
	for (i32 i = 0; i < count; ++i) {
		// New topology brings new uvs, as for the simulated meshes rebuilt every frame (unused for shared atlas_uv quads)
		u32  topology   = shared[i] ? 0 : data[i]->_->index_buffer->version;
		bool const_flip = prev_const[i][0] != slot_const[i][0] || prev_const[i][1] != slot_const[i][1] || prev_const[i][2] != slot_const[i][2];
		bool changed    = (g_context->rtdirty > 0 && !render_path_raytrace_is_bake) || recreated || const_flip || i >= render_path_raytrace_override_count ||
		                  render_path_raytrace_override_shared[i] != shared[i] || render_path_raytrace_override_material[i] != material[i] ||
		                  (!shared[i] && (render_path_raytrace_override_data[i] != data[i] || render_path_raytrace_override_topology[i] != topology));
		render_path_raytrace_override_data[i]     = data[i];
		render_path_raytrace_override_material[i] = material[i];
		render_path_raytrace_override_shared[i]   = shared[i];
		render_path_raytrace_override_topology[i] = topology;
		render_path_raytrace_override_dirty[i]    = changed;
	}
	render_path_raytrace_override_count = count;
}

static bool render_path_raytrace_overrides_visible() {
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *po = g_project->_->paint_objects->buffer[i];
		if ((po->base->visible || mesh_scatter_uses(po)) && tab_meshes_get_linked_override(po) >= 0) {
			return true;
		}
	}
	return false;
}

// Look of the smoke from the constant inputs of the material assigned to the object: base color is the transmittance
// per unit of distance, 1 - occlusion sets the scattering, as for the medium materials
static void render_path_raytrace_volume_look(mesh_object_t *po, f32 *color, f32 *sigma) {
	f32 rgb[3] = {0.75f, 0.75f, 0.78f};
	f32 occ    = 0.9f;
	i32 index  = tab_meshes_get_linked_override(po);
	if (index >= 0 && index < g_project->_->materials->length) {
		slot_material_t  *m = g_project->_->materials->buffer[index];
		ui_node_canvas_t *c = m->canvas;
		for (i32 i = 0; c != NULL && i < c->nodes->length; ++i) {
			ui_node_t *n = c->nodes->buffer[i];
			if (!string_equals(n->type, "OUTPUT_MATERIAL_PBR")) {
				continue;
			}
			bool linked[3] = {false, false, false};
			for (i32 l = 0; l < c->links->length; ++l) {
				ui_node_link_t *link = c->links->buffer[l];
				if (link->to_id == n->id && link->to_socket < 3) {
					linked[link->to_socket] = true;
				}
			}
			ui_node_socket_t *base = n->inputs->buffer[0];
			ui_node_socket_t *ao   = n->inputs->buffer[2];
			if (!linked[0]) {
				memcpy(rgb, base->default_value->buffer, sizeof(f32) * 3);
			}
			if (!linked[2]) {
				occ = ao->default_value->buffer[0];
			}
			break;
		}
	}
	for (i32 k = 0; k < 3; ++k) {
		color[k] = powf(fmaxf(rgb[k], 0.0f), 2.2f);
	}
	*sigma = (1.0f - occ) * (1.0f - occ) * 16.0f;
}

// Triangles of the sparks, their tex coords below 0. One empty triangle when there are none, which keeps the geometry
// holding the grid. The surface of the gas only shows in the other render modes
static gpu_buffer_t *render_path_raytrace_volume_sparks(mesh_volume_t *v, mesh_data_t *data) {
	u32 version = data->_->index_buffer->version;
	if (v->sparks != NULL && v->sparks_data == data && v->sparks_version == version) {
		return v->sparks;
	}
	if (v->sparks != NULL) {
		gpu_buffer_destroy(v->sparks);
		free(v->sparks);
	}
	u32_array_t    *ind   = data->index_array;
	vertex_array_t *tex   = mesh_data_get_vertex_array(data, "tex");
	i32             count = 0;
	for (i32 t = 0; tex != NULL && t + 2 < (i32)ind->length; t += 3) {
		count += tex->values->buffer[ind->buffer[t] * 2 + 1] < 0 ? 3 : 0;
	}
	v->sparks = gpu_create_index_buffer(count > 0 ? count : 3);
	u32 *out  = gpu_index_buffer_lock(v->sparks);
	i32  n    = 0;
	for (i32 t = 0; tex != NULL && t + 2 < (i32)ind->length; t += 3) {
		if (tex->values->buffer[ind->buffer[t] * 2 + 1] < 0) {
			out[n++] = ind->buffer[t];
			out[n++] = ind->buffer[t + 1];
			out[n++] = ind->buffer[t + 2];
		}
	}
	if (count == 0) {
		out[0] = out[1] = out[2] = 0;
	}
	gpu_index_buffer_unlock(v->sparks);
	v->sparks_data    = data;
	v->sparks_version = version;
	return v->sparks;
}

// Smoke or fire object, added with its grid as the texture
static bool render_path_raytrace_add_volume(mesh_object_t *po, i32 g) {
	mesh_volume_t *v = nodes_mesh_is_volume(po) ? mesh_volume_get(po->base->uid) : NULL;
	if (v == NULL || render_path_raytrace_volume_count >= VOLUME_MAX) {
		return false;
	}
	if (v->texture == NULL || v->texture_version != v->version) {
		if (v->texture != NULL) {
			gpu_delete_texture(v->texture);
		}
		buffer_t b         = {.buffer = v->atlas, .length = v->width * v->height * 4};
		v->texture         = gpu_create_texture_from_bytes_raw(&b, v->width, v->height, GPU_TEXTURE_FORMAT_RGBA32);
		v->texture_version = v->version;
	}
	// Record of the volume for the shader, a texel per row, see vol_record in raytrace_brute
	f32 color[3], sigma;
	render_path_raytrace_volume_look(po, color, &sigma);
	f32 rec[20] = {
	    v->min[0],     v->min[1],     v->min[2],     v->cell,     // Grid corner, cell size
	    v->n[0],       v->n[1],       v->n[2],       0.0f,        // Cells
	    color[0],      color[1],      color[2],      sigma,       // Smoke
	    v->box_min[0], v->box_min[1], v->box_min[2], v->emission, // Box around the gas, flame glow
	    v->box_max[0], v->box_max[1], v->box_max[2], 0.0f,
	};
	if (v->record == NULL || memcmp(v->record_data, rec, sizeof(rec)) != 0) {
		if (v->record != NULL) {
			gpu_delete_texture(v->record);
		}
		memcpy(v->record_data, rec, sizeof(rec));
		buffer_t b = {.buffer = (u8 *)v->record_data, .length = sizeof(rec)};
		v->record  = gpu_create_texture_from_bytes_raw(&b, 5, 1, GPU_TEXTURE_FORMAT_RGBA128);
	}
	render_path_raytrace_volume_list |= (u32)g << (5 * render_path_raytrace_volume_count);
	render_path_raytrace_volume_count++;
	render_path_raytrace_volume_mask |= 1u << g;
	gpu_texture_t *textures[3] = {v->texture, v->record, v->texture};
	_gpu_raytrace_as_add(po->data->_->vertex_buffer, render_path_raytrace_volume_sparks(v, po->data), po->base->transform->world_unpack, textures);
	return true;
}

// Sand, fire, and scattered instances, the shader or TLAS needs per-object geometries
static bool render_path_raytrace_special_visible() {
	if (mesh_scatter_has_visible()) {
		return true;
	}
	if (render_path_raytrace_is_bake) {
		return false;
	}
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *po = g_project->_->paint_objects->buffer[i];
		if (po->base->visible && (nodes_mesh_is_granular(po) || nodes_mesh_is_volume(po))) {
			return true;
		}
	}
	return false;
}

static bool render_path_raytrace_overrides_changed() {
	if (render_path_raytrace_sculpt_visible()) {
		return false;
	}
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *po = g_project->_->paint_objects->buffer[i];
		if (!po->base->visible && !mesh_scatter_uses(po)) {
			continue;
		}
		i32 mat  = tab_meshes_get_linked_override(po);
		i32 slot = render_path_raytrace_override_slot(po->data);
		if (mat < 0 ? slot >= 0 : (slot < 0 || render_path_raytrace_override_material[slot] != mat)) {
			return true;
		}
		if (slot >= 0) {
			if (render_path_raytrace_material_is_atlas_uv(mat) != render_path_raytrace_override_shared[slot]) {
				return true;
			}
			bool is_const[3];
			u8   rgba[3][4];
			render_path_raytrace_analyze_override(mat, is_const, rgba);
			for (i32 k = 0; k < 3; ++k) {
				if (is_const[k] != render_path_raytrace_override_const[slot][k] ||
				    (is_const[k] && memcmp(rgba[k], render_path_raytrace_override_const_rgba[slot][k], 4) != 0)) {
					return true;
				}
			}
		}
	}
	return false;
}

void render_path_raytrace_commands(bool use_live_layer) {
	if (render_path_raytrace_ready && !render_path_raytrace_is_bake && render_path_raytrace_overrides_changed()) {
		render_path_raytrace_ready = false;
	}
	bool rebuilt = !render_path_raytrace_ready || render_path_raytrace_is_bake;
	if (rebuilt) {
		render_path_raytrace_ready = true;
		if (render_path_raytrace_is_bake) {
			render_path_raytrace_is_bake     = false;
			render_path_raytrace_init_shader = true;
		}
		char *mode = config_is_raytrace_fast() ? "core" : "full";
		render_path_raytrace_raytrace_init(string("raytrace_brute_%s%s", mode, render_path_raytrace_ext), true);
		render_path_raytrace_last_envmap = NULL;
	}

	if (!g_context->envmap_loaded) {
		context_load_envmap();
		context_update_envmap();
	}

	world_data_t  *probe        = scene_world;
	gpu_texture_t *saved_envmap = g_context->show_envmap_blur ? probe->_->radiance_mipmaps->buffer[0] : g_context->saved_envmap;

	////
	if (render_path_raytrace_last_envmap != saved_envmap) {
		render_path_raytrace_last_envmap = saved_envmap;

		gpu_texture_t *bnoise_sobol    = data_get_texture("bnoise_sobol.k");
		gpu_texture_t *bnoise_scramble = data_get_texture("bnoise_scramble.k");
		gpu_texture_t *bnoise_rank     = data_get_texture("bnoise_rank.k");

		if (scene_world->envmap != NULL) {
			render_path_raytrace_build_env_cdf(scene_world->envmap);
		}

		slot_layer_t *l = layers_flatten(true, NULL);
		gpu_raytrace_set_textures(l->texpaint, l->texpaint_nor, l->texpaint_pack, saved_envmap, bnoise_sobol, bnoise_scramble, bnoise_rank,
		                          render_path_raytrace_env_cdf);
	}
	////

	bool is_live = g_config->brush_live && render_path_paint_live_layer_drawn > 0 && render_path_paint_live_layer != NULL;
	if (g_context->pdirty > 0 || g_context->rtdirty > 0 || is_live) {
		slot_layer_t  *layer          = g_context->layer;
		gpu_texture_t *_texpaint      = layer->texpaint;
		gpu_texture_t *_texpaint_nor  = layer->texpaint_nor;
		gpu_texture_t *_texpaint_pack = layer->texpaint_pack;
		if (is_live) {
			layer->texpaint = render_path_paint_live_layer->texpaint;
			if (slot_layer_is_layer(layer)) {
				layer->texpaint_nor  = render_path_paint_live_layer->texpaint_nor;
				layer->texpaint_pack = render_path_paint_live_layer->texpaint_pack;
			}
		}
		layers_flatten(true, NULL);
		if (is_live) {
			layer->texpaint      = _texpaint;
			layer->texpaint_nor  = _texpaint_nor;
			layer->texpaint_pack = _texpaint_pack;
		}
		if (g_context->rtdirty > 0 && !rebuilt) {
			render_path_raytrace_draw_overrides(true);
		}
		g_context->rtdirty = 0;
	}

	camera_object_t *cam                  = scene_camera;
	transform_t     *ct                   = cam->base->transform;
	render_path_raytrace_help_mat         = cam->v;
	render_path_raytrace_help_mat         = mat4_mult_mat(render_path_raytrace_help_mat, cam->p);
	render_path_raytrace_help_mat         = mat4_inv(render_path_raytrace_help_mat);
	render_path_raytrace_f32a->buffer[0]  = transform_world_x(ct);
	render_path_raytrace_f32a->buffer[1]  = transform_world_y(ct);
	render_path_raytrace_f32a->buffer[2]  = transform_world_z(ct);
	render_path_raytrace_f32a->buffer[3]  = render_path_raytrace_frame;
	render_path_raytrace_f32a->buffer[4]  = render_path_raytrace_help_mat.m00;
	render_path_raytrace_f32a->buffer[5]  = render_path_raytrace_help_mat.m01;
	render_path_raytrace_f32a->buffer[6]  = render_path_raytrace_help_mat.m02;
	render_path_raytrace_f32a->buffer[7]  = render_path_raytrace_help_mat.m03;
	render_path_raytrace_f32a->buffer[8]  = render_path_raytrace_help_mat.m10;
	render_path_raytrace_f32a->buffer[9]  = render_path_raytrace_help_mat.m11;
	render_path_raytrace_f32a->buffer[10] = render_path_raytrace_help_mat.m12;
	render_path_raytrace_f32a->buffer[11] = render_path_raytrace_help_mat.m13;
	render_path_raytrace_f32a->buffer[12] = render_path_raytrace_help_mat.m20;
	render_path_raytrace_f32a->buffer[13] = render_path_raytrace_help_mat.m21;
	render_path_raytrace_f32a->buffer[14] = render_path_raytrace_help_mat.m22;
	render_path_raytrace_f32a->buffer[15] = render_path_raytrace_help_mat.m23;
	render_path_raytrace_f32a->buffer[16] = render_path_raytrace_help_mat.m30;
	render_path_raytrace_f32a->buffer[17] = render_path_raytrace_help_mat.m31;
	render_path_raytrace_f32a->buffer[18] = render_path_raytrace_help_mat.m32;
	render_path_raytrace_f32a->buffer[19] = render_path_raytrace_help_mat.m33;
	render_path_raytrace_f32a->buffer[20] = scene_world->strength;
	if (!g_context->show_envmap) {
		render_path_raytrace_f32a->buffer[20] = -render_path_raytrace_f32a->buffer[20];
	}
	render_path_raytrace_f32a->buffer[21] = g_context->envmap_angle;
	render_path_raytrace_f32a->buffer[22] = render_path_raytrace_uv_scale;
	// Env sampling in bit 0, grain geometries above
	render_path_raytrace_f32a->buffer[23] = (f32)((render_path_raytrace_env_cdf != NULL ? 1u : 0u) | (render_path_raytrace_grain_mask << 1));
	render_path_raytrace_f32a->buffer[24] = (f32)render_path_raytrace_volume_mask;
	render_path_raytrace_f32a->buffer[25] = (f32)render_path_raytrace_volume_count;
	// Volume indices in bits 0..19, scene emission/subsurface matid presence in bit 20
	u32 matid_bit                         = render_path_raytrace_scene_has_matid() ? (1u << 20) : 0u;
	render_path_raytrace_f32a->buffer[26] = (f32)(render_path_raytrace_volume_list | matid_bit);
	render_path_raytrace_f32a->buffer[27] = render_path_raytrace_dof * 0.05;
	render_path_raytrace_f32a->buffer[28] = powf(color_get_rb(render_path_raytrace_fog_color) / 255.0f, 2.2f);
	render_path_raytrace_f32a->buffer[29] = powf(color_get_gb(render_path_raytrace_fog_color) / 255.0f, 2.2f);
	render_path_raytrace_f32a->buffer[30] = powf(color_get_bb(render_path_raytrace_fog_color) / 255.0f, 2.2f);
	render_path_raytrace_f32a->buffer[31] = render_path_raytrace_fog_density;

	if (render_path_base_buf_swapped) {
		render_path_base_swap_buf("buf");
	}

	if (render_path_raytrace_frame < g_config->pathtrace_frames) {
		render_target_t *framebuffer = any_map_get(render_path_render_targets, "buf");
		_gpu_raytrace_dispatch_rays(framebuffer->_image, render_path_raytrace_f32a);
		render_path_raytrace_frame++;
	}

	g_context->ddirty--;
	g_context->pdirty--;
}

void render_path_raytrace_raytrace_init(char *shader_name, bool build) {
	if (render_path_raytrace_init_shader) {
		render_path_raytrace_init_shader = false;
		buffer_t *shader                 = data_get_blob(shader_name);
		_gpu_raytrace_init(shader);
	}

	if (build && g_context->merged_object == NULL) {
		mesh_object_t_array_t *visibles = util_mesh_get_visible();
		util_mesh_merge(visibles);
		array_delete(visibles);
	}

	_gpu_raytrace_as_init();
	render_path_raytrace_grain_mask     = 0;
	render_path_raytrace_volume_mask    = 0;
	render_path_raytrace_volume_list    = 0;
	render_path_raytrace_volume_count   = 0;
	render_path_raytrace_geometry_count = 0;

	mesh_object_t *merged = g_context->merged_object;
	bool           moving = render_path_raytrace_moving || tab_timeline_playing;
	if (merged != NULL && (merged->base->visible || util_mesh_udim_active()) && !util_mesh_merged_stale &&
	    (render_path_raytrace_sculpt_visible() ||
	     (!render_path_raytrace_overrides_visible() && !moving && !util_mesh_merged_partial() && !render_path_raytrace_special_visible()))) {
		render_path_raytrace_override_count = 0;
		transform_t *t                      = merged->base->transform;
		t->scale_world                      = merged->data->scale_pos;
		transform_build_matrix(t);
		_gpu_raytrace_as_add(merged->data->_->vertex_buffer, merged->data->_->index_buffer, t->world_unpack, NULL);
	}
	else {
		render_path_raytrace_update_overrides();
		for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
			mesh_object_t *po = g_project->_->paint_objects->buffer[i];
			if (!po->base->visible) {
				continue;
			}
			if (!render_path_raytrace_is_bake && po->data->_->index_buffer->count > 0) {
				i32 g = render_path_raytrace_geometry_index(po->data->_->vertex_buffer);
				if (g >= 0 && nodes_mesh_is_granular(po)) {
					render_path_raytrace_grain_mask |= 1u << g;
				}
				if (g >= 0 && render_path_raytrace_add_volume(po, g)) {
					continue;
				}
			}
			i32 slot = render_path_raytrace_override_slot(po->data);
			if (slot < 0) {
				_gpu_raytrace_as_add(po->data->_->vertex_buffer, po->data->_->index_buffer, po->base->transform->world_unpack, NULL);
				continue;
			}
			gpu_texture_t *a = render_path_raytrace_override_texture(slot, 'a');
			gpu_texture_t *textures[3];
			if (render_path_raytrace_is_bake) {
				textures[0] = NULL;
				textures[1] = NULL;
				textures[2] = a;
			}
			else {
				textures[0] = a;
				textures[1] = render_path_raytrace_override_texture(slot, 'b');
				textures[2] = render_path_raytrace_override_texture(slot, 'c');
			}
			_gpu_raytrace_as_add(po->data->_->vertex_buffer, po->data->_->index_buffer, po->base->transform->world_unpack, textures);
		}
		mesh_scatter_raytrace_add(render_path_raytrace_override_slot, render_path_raytrace_override_texture, render_path_raytrace_is_bake);
	}

	_gpu_raytrace_as_build();
	render_path_raytrace_draw_overrides(false);
}

void render_path_raytrace_draw(bool use_live_layer) {
	bool is_live   = g_config->brush_live && render_path_paint_live_layer_drawn > 0;
	bool is_player = base_player;
	if (g_context->ddirty > 1 || g_context->pdirty > 0 || is_live || is_player) {
		render_path_raytrace_frame = 0;
	}

	render_path_raytrace_commands(use_live_layer);
	render_path_set_target("buf", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_gizmo_draw();
	render_path_set_target("buf", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_compass();
	render_path_set_target("last", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_path_bind_target("buf", "tex");
	render_path_draw_shader("Scene/compositor_pass/compositor_pass");
	render_path_base_draw_bloom("buf", "last");
	render_path_set_target("last", NULL, "main", GPU_CLEAR_NONE, 0, 0.0);
	render_grid();
	render_path_set_target("last", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_envsphere();
	render_pathsphere();
	render_path_set_target("", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_path_bind_target("last", "tex");
	render_path_draw_shader("Scene/copy_pass/copyFB_pass");
	render_path_paint_commands_cursor();
}
