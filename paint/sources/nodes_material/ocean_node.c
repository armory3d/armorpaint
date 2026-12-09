
#include "../global.h"

static char *str_ocean_noise = "\
float ocean_hash21(float2 p) { \
	float3 p3 = frac(float3(p.x, p.y, p.x) * 0.1031); \
	p3 = p3 + dot(p3, float3(p3.y, p3.z, p3.x) + 33.33); \
	return frac((p3.x + p3.y) * p3.z); \
} \
float ocean_vnoise(float2 p) { \
	float2 i = floor(p); \
	float2 f = frac(p); \
	float2 u = f * f * (3.0 - 2.0 * f); \
	float a = ocean_hash21(i); \
	float b = ocean_hash21(i + float2(1.0, 0.0)); \
	float c = ocean_hash21(i + float2(0.0, 1.0)); \
	float d = ocean_hash21(i + float2(1.0, 1.0)); \
	return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y); \
} \
float ocean_foam_lace(float2 p) { \
	float2 warp = float2(ocean_vnoise(p * 0.65 + float2(3.1, 7.4)), ocean_vnoise(p * 0.65 + float2(19.2, 11.8))); \
	float2 q = p + (warp - float2(0.5, 0.5)) * 1.35; \
	float f1 = ocean_vnoise(q); \
	float f2 = ocean_vnoise(q * 2.17 + float2(17.3, 9.2)); \
	float f3 = ocean_vnoise(q * 4.53 + float2(5.1, 28.7)); \
	float f4 = ocean_vnoise(q * 9.31 + float2(31.4, 14.9)); \
	float f5 = ocean_vnoise(q * 19.7 + float2(12.6, 41.2)); \
	float fbm = f1 * 0.36 + f2 * 0.28 + f3 * 0.18 + f4 * 0.11 + f5 * 0.07; \
	float web = 1.0 - abs(f3 * 2.0 - 1.0); \
	float bubbles = 1.0 - abs(f4 * 2.0 - 1.0); \
	return clamp(fbm * 0.62 + web * web * 0.24 + bubbles * bubbles * 0.14, 0.0, 1.0); \
} \
float2 ocean_capillary_grad(float2 p, float t) { \
	float2 p0 = float2(p.x * 1.15, p.y * 0.72) + float2(t * 0.22, t * 0.14); \
	float2 p1 = float2(p.x * 2.35, p.y * 1.65) - float2(t * 0.18, -t * 0.27); \
	float2 p2 = float2(p.x * 5.2, p.y * 3.9) + float2(t * 0.35, -t * 0.21); \
	float e = 0.035; \
	float gx = (ocean_vnoise(p0 + float2(e, 0.0)) - ocean_vnoise(p0 - float2(e, 0.0))) * 0.50 \
	         + (ocean_vnoise(p1 + float2(e, 0.0)) - ocean_vnoise(p1 - float2(e, 0.0))) * 0.33 \
	         + (ocean_vnoise(p2 + float2(e, 0.0)) - ocean_vnoise(p2 - float2(e, 0.0))) * 0.17; \
	float gy = (ocean_vnoise(p0 + float2(0.0, e)) - ocean_vnoise(p0 - float2(0.0, e))) * 0.50 \
	         + (ocean_vnoise(p1 + float2(0.0, e)) - ocean_vnoise(p1 - float2(0.0, e))) * 0.33 \
	         + (ocean_vnoise(p2 + float2(0.0, e)) - ocean_vnoise(p2 - float2(0.0, e))) * 0.17; \
	return float2(gx, gy) / (2.0 * e); \
} \
";

static char *ocean_node_write(ui_node_t *node) {
	char *store = parser_material_store_var_name(node);
	char *key   = string_tmp("%s_ocean", store);
	if (string_array_index_of(parser_material_parsed, key) == -1) {
		any_array_push(parser_material_parsed, string_copy(key));
		node_shader_add_function(parser_material_kong, str_ocean_noise);
		node_shader_add_texture(parser_material_kong, "texocean_shade", "_texocean_shade");
		node_shader_add_constant(parser_material_kong, "float2 texocean_shade_size", "_size(_texocean_shade)");
		node_shader_add_constant(parser_material_kong, "float ocean_frame", "_timeline_frame");

		char *water_col    = parser_material_parse_vector_input(node->inputs->buffer[0]);
		char *foam_col     = parser_material_parse_vector_input(node->inputs->buffer[1]);
		char *rough_in     = parser_material_parse_value_input(node->inputs->buffer[2], false);
		char *clarity_in   = parser_material_parse_value_input(node->inputs->buffer[3], false);
		char *foam_mult    = parser_material_parse_value_input(node->inputs->buffer[4], false);
		char *detail_str   = parser_material_parse_value_input(node->inputs->buffer[5], false);
		char *detail_scale = parser_material_parse_value_input(node->inputs->buffer[6], false);

		char *uv_src = parser_material_atlas_uv ? "tex_coord_atlas" : "tex_coord";
		parser_material_write(parser_material_kong, string_tmp("float2 %s_uv = float2(frac(%s.x), 1.0 - frac(%s.y));", store, uv_src, uv_src));
		parser_material_write(parser_material_kong, string_tmp("float2 %s_half = float2(0.5, 0.5) / max(constants.texocean_shade_size, float2(1.0, 1.0));", store));
		parser_material_write(parser_material_kong, string_tmp("float2 %s_suv = clamp(%s_uv, %s_half, float2(1.0, 1.0) - %s_half);", store, store, store, store));
		parser_material_write(parser_material_kong, string_tmp("float4 %s_s = float4(0.5, 0.5, 0.0, 0.5);", store));
		parser_material_write(parser_material_kong, string_tmp("if (constants.texocean_shade_size.x > 1.5) { %s_s = sample_lod(texocean_shade, sampler_linear, %s_suv, 0.0); }", store, store));

		// Multi-octave lacy cellular seafoam at full material resolution (100% continuous volumetric foam - zero hard matid edges)
		parser_material_write(parser_material_kong, string_tmp("float %s_t = constants.ocean_frame / 24.0;", store));
		parser_material_write(parser_material_kong, string_tmp("float %s_dscale = max(%s, 0.5);", store, detail_scale));
		parser_material_write(parser_material_kong, string_tmp("float %s_lace = ocean_foam_lace(%s_uv * (%s_dscale * 2.8) + float2(%s_t * 0.07, %s_t * 0.03));", store, store, store, store, store));
		parser_material_write(parser_material_kong, string_tmp("float %s_micro = ocean_vnoise(%s_uv * (%s_dscale * 34.0) - float2(%s_t * 0.12, %s_t * 0.08));", store, store, store, store, store));
		parser_material_write(parser_material_kong, string_tmp("float %s_raw_foam = clamp(%s_s.b * (%s), 0.0, 1.6);", store, store, foam_mult));
		// Feathered bubbly water veil -> dense frothy volumetric seafoam
		parser_material_write(parser_material_kong, string_tmp("float %s_aero = smoothstep(0.12, 0.58, %s_raw_foam * (0.45 + 0.95 * %s_lace));", store, store, store));
		parser_material_write(parser_material_kong, string_tmp("float %s_foam = smoothstep(0.30, 0.80, %s_raw_foam * (0.35 + 0.85 * %s_lace + 0.25 * %s_micro));", store, store, store, store));

		// Subsurface crest translucency: deep troughs stay rich ocean sapphire, thin sunlit crests glow emerald-turquoise
		parser_material_write(parser_material_kong, string_tmp("float %s_crest = smoothstep(0.45, 0.82, %s_s.a);", store, store));
		parser_material_write(parser_material_kong, string_tmp("float3 %s_deep = (%s) * float3(0.36, 0.62, 0.82);", store, water_col));
		parser_material_write(parser_material_kong, string_tmp("float3 %s_shallow = min((%s) * float3(0.70, 1.38, 1.24), float3(1.0, 1.0, 1.0));", store, water_col));
		parser_material_write(parser_material_kong, string_tmp("float3 %s_wcol = lerp(%s_deep, %s_shallow, %s_crest);", store, store, store, store));
		// Smoothly transition into frothy bright volumetric seafoam (high-density scattering, no binary matid jump)
		parser_material_write(parser_material_kong, string_tmp("float3 %s_acol = lerp(%s_wcol, (%s) * float3(0.84, 0.96, 0.98), %s_aero * 0.65);", store, store, foam_col, store));
		parser_material_write(parser_material_kong, string_tmp("float3 %s_col = lerp(%s_acol, %s, %s_foam);", store, store, foam_col, store));

		// Occlusion controls volume clarity: troughs clearer, crests glow, foam drops to 0.0 (sigma=16 dense white multiple scatter!)
		parser_material_write(parser_material_kong, string_tmp("float %s_base_occ = clamp(%s, 0.0, 1.0);", store, clarity_in));
		parser_material_write(parser_material_kong, string_tmp("float %s_wocc = clamp(%s_base_occ - %s_crest * 0.16 - %s_aero * 0.42, 0.08, 1.0);", store, store, store, store));
		parser_material_write(parser_material_kong, string_tmp("float %s_occ = lerp(%s_wocc, 0.0, %s_foam);", store, store, store));

		// Roughness: crisp water -> frothy aerated water -> diffuse whitecap foam
		parser_material_write(parser_material_kong, string_tmp("float %s_wrough = lerp(clamp(%s, 0.005, 1.0), 0.34, %s_aero);", store, rough_in, store));
		parser_material_write(parser_material_kong, string_tmp("float %s_rough = lerp(%s_wrough, 0.88, %s_foam);", store, store, store));
		// Metallic encodes IOR = 1.0 + metallic (1.333 for clear water -> 1.02 for dense foamy bubbles)
		parser_material_write(parser_material_kong, string_tmp("float %s_met = lerp(0.333, 0.02, %s_foam);", store, store));
		// Keep entire surface in the continuous dielectric/subsurface medium path so foam dissolves smoothly with zero blocky edges
		parser_material_write(parser_material_kong, string_tmp("float %s_subs = 1.0;", store));

		// High-res FFT residual detail normal + 3-octave wind-aligned capillary micro-ripples + sub-LSB dither
		parser_material_write(parser_material_kong, string_tmp("float2 %s_nxy = (%s_s.rg * 2.0 - float2(1.0, 1.0)) * (%s);", store, store, detail_str));
		parser_material_write(parser_material_kong, string_tmp("float2 %s_cap = ocean_capillary_grad(%s_uv * (%s_dscale * 3.8), %s_t) * (0.075 * (%s));", store, store, store, store, detail_str));
		parser_material_write(parser_material_kong, string_tmp("float2 %s_dith = float2(ocean_hash21(%s_uv * 2048.0) - 0.5, ocean_hash21(%s_uv * 2048.0 + float2(71.3, 19.7)) - 0.5) * 0.004;", store, store, store));
		parser_material_write(parser_material_kong, string_tmp("float2 %s_ntot = (%s_nxy - %s_cap) * (1.0 - %s_foam * 0.65) + %s_dith;", store, store, store, store, store));
		parser_material_write(parser_material_kong, string_tmp("float3 %s_nor = normalize(float3(%s_ntot.x, %s_ntot.y, 1.0)) * 0.5 + float3(0.5, 0.5, 0.5);", store, store, store));
	}
	return store;
}

char *ocean_node_vector(ui_node_t *node, ui_node_socket_t *socket) {
	char *store = ocean_node_write(node);
	if (socket == node->outputs->buffer[4]) {
		return string_tmp("%s_nor", store);
	}
	return string_tmp("%s_col", store);
}

char *ocean_node_value(ui_node_t *node, ui_node_socket_t *socket) {
	char *store = ocean_node_write(node);
	if (socket == node->outputs->buffer[1]) {
		return string_tmp("%s_occ", store);
	}
	if (socket == node->outputs->buffer[2]) {
		return string_tmp("%s_rough", store);
	}
	if (socket == node->outputs->buffer[3]) {
		return string_tmp("%s_met", store);
	}
	if (socket == node->outputs->buffer[5]) {
		return string_tmp("%s_subs", store);
	}
	if (socket == node->outputs->buffer[6]) {
		return string_tmp("%s_foam", store);
	}
	return string_tmp("%s_s.a", store);
}

void ocean_node_init() {
	ui_node_t *n = nodes_mesh_def(nodes_material_texture, _tr("Ocean"), "OCEAN", 0xff4982a0, NULL);

	any_array_push(n->inputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Water Color"),
	                                                                   .type          = "RGBA",
	                                                                   .color         = 0xffc7c729,
	                                                                   .default_value = f32_array_create_xyzw(0.18, 0.62, 0.76, 1.0),
	                                                                   .min           = 0.0,
	                                                                   .max           = 1.0,
	                                                                   .precision     = 100,
	                                                                   .display       = 0}));
	any_array_push(n->inputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Foam Color"),
	                                                                   .type          = "RGBA",
	                                                                   .color         = 0xffc7c729,
	                                                                   .default_value = f32_array_create_xyzw(0.94, 0.96, 0.98, 1.0),
	                                                                   .min           = 0.0,
	                                                                   .max           = 1.0,
	                                                                   .precision     = 100,
	                                                                   .display       = 0}));
	nodes_mesh_def_value(n, _tr("Roughness"), 0.025, 0.0, 0.5, 1000);
	nodes_mesh_def_value(n, _tr("Clarity"), 0.78, 0.0, 1.0, 100);
	nodes_mesh_def_value(n, _tr("Foam"), 1.0, 0.0, 3.0, 100);
	nodes_mesh_def_value(n, _tr("Detail"), 1.0, 0.0, 4.0, 100);
	nodes_mesh_def_value(n, _tr("Detail Scale"), 12.0, 1.0, 64.0, 10);

	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Base Color"),
	                                                                    .type          = "RGBA",
	                                                                    .color         = 0xffc7c729,
	                                                                    .default_value = f32_array_create_xyzw(0.18, 0.62, 0.76, 1.0),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));
	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Occlusion"),
	                                                                    .type          = "VALUE",
	                                                                    .color         = 0xffa1a1a1,
	                                                                    .default_value = f32_array_create_x(0.78),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));
	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Roughness"),
	                                                                    .type          = "VALUE",
	                                                                    .color         = 0xffa1a1a1,
	                                                                    .default_value = f32_array_create_x(0.025),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));
	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Metallic"),
	                                                                    .type          = "VALUE",
	                                                                    .color         = 0xffa1a1a1,
	                                                                    .default_value = f32_array_create_x(0.333),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));
	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Normal"),
	                                                                    .type          = "VECTOR",
	                                                                    .color         = 0xff6363c7,
	                                                                    .default_value = f32_array_create_xyz(0.5, 0.5, 1.0),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));
	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Subsurface"),
	                                                                    .type          = "VALUE",
	                                                                    .color         = 0xffa1a1a1,
	                                                                    .default_value = f32_array_create_x(1.0),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));
	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Foam"),
	                                                                    .type          = "VALUE",
	                                                                    .color         = 0xffa1a1a1,
	                                                                    .default_value = f32_array_create_x(0.0),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));
	any_array_push(n->outputs, ui_node_socket_create((ui_node_socket_t){.name          = _tr("Crest"),
	                                                                    .type          = "VALUE",
	                                                                    .color         = 0xffa1a1a1,
	                                                                    .default_value = f32_array_create_x(0.5),
	                                                                    .min           = 0.0,
	                                                                    .max           = 1.0,
	                                                                    .precision     = 100}));

	any_map_set(parser_material_node_vectors, "OCEAN", ocean_node_vector);
	any_map_set(parser_material_node_values, "OCEAN", ocean_node_value);
}
