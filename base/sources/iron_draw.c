#include "iron_draw.h"
#include "const_data.h"
#include "iron_file.h"
#include "iron_gpu.h"
#include "iron_math.h"
#include "iron_simd.h"
#include "iron_string.h"
#include "iron_system.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define DRAW_BATCH_QUADS         512
#define DRAW_VB_QUADS            8192
#define DRAW_FONT_FLATNESS       0.1f
#define DRAW_FONT_COVERAGE_GAMMA 0.8f
#define DRAW_FONT_BEARING_LOSS   0.2f

draw_font_t   *draw_font = NULL;
int            draw_font_size;
gpu_texture_t *_draw_current = NULL;

static mat3_t          draw_transform;
static uint32_t        draw_color           = 0;
static gpu_pipeline_t *draw_custom_pipeline = NULL;

int                           draw_vb_index = 0;
static gpu_buffer_t           draw_vbs[GPU_FRAMES_IN_FLIGHT];
static gpu_buffer_t           draw_ib;
static gpu_vertex_structure_t draw_structure;

// *_fb_pipeline variants draw into the framebuffer
static gpu_pipeline_t image_pipeline;
static gpu_pipeline_t image_fb_pipeline;
static gpu_pipeline_t image_r8_pipeline;
static int            image_tex_unit;
static gpu_pipeline_t rect_pipeline;
static gpu_pipeline_t rect_fb_pipeline;
static gpu_pipeline_t tris_pipeline;
static gpu_pipeline_t tris_fb_pipeline;
static gpu_pipeline_t text_pipeline;
static gpu_pipeline_t text_fb_pipeline;
static int            text_tex_unit;

static i32_array_t *draw_font_glyph_blocks = NULL;
static i32_array_t *draw_font_glyphs       = NULL;
static int          draw_glyphs_version    = 0;

static float          *draw_batch_verts    = NULL;
static int             draw_batch_count    = 0;
static gpu_pipeline_t *draw_batch_pipeline = NULL;
static gpu_texture_t  *draw_batch_texture  = NULL;

static uint8_t _draw_color_r(uint32_t color) {
	return (color & 0x00ff0000) >> 16;
}

static uint8_t _draw_color_g(uint32_t color) {
	return (color & 0x0000ff00) >> 8;
}

static uint8_t _draw_color_b(uint32_t color) {
	return (color & 0x000000ff);
}

static uint8_t _draw_color_a(uint32_t color) {
	return (color) >> 24;
}

static uint32_t _draw_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
	return (a << 24) | (r << 16) | (g << 8) | b;
}

static float vw() {
	return _draw_current != NULL ? _draw_current->width : iron_window_width();
}

static float vh() {
	return _draw_current != NULL ? _draw_current->height : iron_window_height();
}

static void draw_pipeline_init(gpu_pipeline_t *pipe, gpu_shader_t *vert, gpu_shader_t *frag) {
	gpu_pipeline_init(pipe);
	pipe->input_layout            = &draw_structure;
	pipe->blend_source            = GPU_BLEND_ONE;
	pipe->blend_destination       = GPU_BLEND_INV_SOURCE_ALPHA;
	pipe->alpha_blend_source      = GPU_BLEND_ONE;
	pipe->alpha_blend_destination = GPU_BLEND_INV_SOURCE_ALPHA;
	pipe->vertex_shader           = vert;
	pipe->fragment_shader         = frag;
}

void draw_init(buffer_t *image_vert, buffer_t *image_frag, buffer_t *rect_vert, buffer_t *rect_frag, buffer_t *tris_vert, buffer_t *tris_frag,
               buffer_t *text_vert, buffer_t *text_frag) {
	draw_transform = mat3_nan();

	draw_structure.size = 0;
	gpu_vertex_structure_add(&draw_structure, "pos", GPU_VERTEX_DATA_F32_2X);
	gpu_vertex_structure_add(&draw_structure, "tex", GPU_VERTEX_DATA_F32_2X);
	gpu_vertex_structure_add(&draw_structure, "col", GPU_VERTEX_DATA_F32_4X);

	for (int i = 0; i < GPU_FRAMES_IN_FLIGHT; ++i) {
		gpu_vertex_buffer_init(&draw_vbs[i], DRAW_VB_QUADS * 4, &draw_structure);
		draw_vbs[i].cpu_write = true;
	}

	gpu_index_buffer_init(&draw_ib, DRAW_BATCH_QUADS * 6);
	int *indices = gpu_index_buffer_lock(&draw_ib);
	for (int i = 0; i < DRAW_BATCH_QUADS; ++i) {
		int base           = i * 4;
		indices[i * 6]     = base;
		indices[i * 6 + 1] = base + 1;
		indices[i * 6 + 2] = base + 2;
		indices[i * 6 + 3] = base;
		indices[i * 6 + 4] = base + 2;
		indices[i * 6 + 5] = base + 3;
	}
	gpu_index_buffer_unlock(&draw_ib);

	gpu_shader_t vert_shader;
	gpu_shader_t frag_shader;

	// Image painter
	{
		gpu_shader_init(&vert_shader, image_vert->buffer, image_vert->length, GPU_SHADER_TYPE_VERTEX);
		gpu_shader_init(&frag_shader, image_frag->buffer, image_frag->length, GPU_SHADER_TYPE_FRAGMENT);
		draw_pipeline_init(&image_pipeline, &vert_shader, &frag_shader);
		gpu_pipeline_compile(&image_pipeline);
		image_tex_unit = 0;

		draw_pipeline_init(&image_fb_pipeline, &vert_shader, &frag_shader);
		image_fb_pipeline.color_attachment[0] = GPU_TEXTURE_FORMAT_FRAMEBUFFER;
		gpu_pipeline_compile(&image_fb_pipeline);

		draw_pipeline_init(&image_r8_pipeline, &vert_shader, &frag_shader);
		image_r8_pipeline.color_attachment[0] = GPU_TEXTURE_FORMAT_R8;
		gpu_pipeline_compile(&image_r8_pipeline);

		gpu_shader_destroy(&vert_shader);
		gpu_shader_destroy(&frag_shader);
	}

	// Rect painter
	{
		gpu_shader_init(&vert_shader, rect_vert->buffer, rect_vert->length, GPU_SHADER_TYPE_VERTEX);
		gpu_shader_init(&frag_shader, rect_frag->buffer, rect_frag->length, GPU_SHADER_TYPE_FRAGMENT);
		draw_pipeline_init(&rect_pipeline, &vert_shader, &frag_shader);
		rect_pipeline.blend_source = GPU_BLEND_SOURCE_ALPHA;
		gpu_pipeline_compile(&rect_pipeline);

		draw_pipeline_init(&rect_fb_pipeline, &vert_shader, &frag_shader);
		rect_fb_pipeline.blend_source        = GPU_BLEND_SOURCE_ALPHA;
		rect_fb_pipeline.color_attachment[0] = GPU_TEXTURE_FORMAT_FRAMEBUFFER;
		gpu_pipeline_compile(&rect_fb_pipeline);

		gpu_shader_destroy(&vert_shader);
		gpu_shader_destroy(&frag_shader);
	}

	// Tris painter
	{
		gpu_shader_init(&vert_shader, tris_vert->buffer, tris_vert->length, GPU_SHADER_TYPE_VERTEX);
		gpu_shader_init(&frag_shader, tris_frag->buffer, tris_frag->length, GPU_SHADER_TYPE_FRAGMENT);
		draw_pipeline_init(&tris_pipeline, &vert_shader, &frag_shader);
		tris_pipeline.blend_source = GPU_BLEND_SOURCE_ALPHA;
		gpu_pipeline_compile(&tris_pipeline);

		draw_pipeline_init(&tris_fb_pipeline, &vert_shader, &frag_shader);
		tris_fb_pipeline.blend_source        = GPU_BLEND_SOURCE_ALPHA;
		tris_fb_pipeline.color_attachment[0] = GPU_TEXTURE_FORMAT_FRAMEBUFFER;
		gpu_pipeline_compile(&tris_fb_pipeline);

		gpu_shader_destroy(&vert_shader);
		gpu_shader_destroy(&frag_shader);
	}

	// Text painter
	{
		gpu_shader_init(&vert_shader, text_vert->buffer, text_vert->length, GPU_SHADER_TYPE_VERTEX);
		gpu_shader_init(&frag_shader, text_frag->buffer, text_frag->length, GPU_SHADER_TYPE_FRAGMENT);
		draw_pipeline_init(&text_pipeline, &vert_shader, &frag_shader);
		text_pipeline.blend_source = GPU_BLEND_SOURCE_ALPHA;
		gpu_pipeline_compile(&text_pipeline);
		text_tex_unit = 0;

		draw_pipeline_init(&text_fb_pipeline, &vert_shader, &frag_shader);
		text_fb_pipeline.blend_source        = GPU_BLEND_SOURCE_ALPHA;
		text_fb_pipeline.color_attachment[0] = GPU_TEXTURE_FORMAT_FRAMEBUFFER;
		gpu_pipeline_compile(&text_fb_pipeline);

		gpu_shader_destroy(&vert_shader);
		gpu_shader_destroy(&frag_shader);
	}
}

void draw_flush(void) {
	if (draw_batch_count == 0) {
		return;
	}

	gpu_buffer_t *vb = &draw_vbs[gpu_frame_index];
	vb->start        = draw_vb_index * 4;
	vb->count        = draw_batch_count * 4;
	gpu_vertex_buffer_unlock(vb);
	vb->count        = DRAW_VB_QUADS * 4;
	draw_batch_verts = NULL;

	gpu_set_pipeline(draw_batch_pipeline);
	if (draw_batch_texture != NULL) {
		gpu_set_texture(0, draw_batch_texture);
	}
	gpu_set_vertex_buffer(vb);
	gpu_set_index_buffer(&draw_ib);
	draw_ib.count = draw_batch_count * 6;
	gpu_draw();

	draw_vb_index += draw_batch_count;
#ifdef IRON_WASM
	static int flushes = 0;
	if (++flushes == 64) {
		flushes = 0;
		gpu_execute_and_wait();
	}
#endif
	draw_batch_count    = 0;
	draw_batch_pipeline = NULL;
	draw_batch_texture  = NULL;
}

static void draw_push(gpu_pipeline_t *pipeline, gpu_texture_t *tex, float x0, float y0, float u0, float v0, float x1, float y1, float u1, float v1, float x2,
                      float y2, float u2, float v2, float x3, float y3, float u3, float v3, float r, float g, float b, float a) {

	if (draw_batch_pipeline != NULL && (draw_batch_pipeline != pipeline || draw_batch_texture != tex)) {
		draw_flush();
	}
	if (draw_batch_count >= DRAW_BATCH_QUADS) {
		draw_flush();
	}
	draw_batch_pipeline = pipeline;
	draw_batch_texture  = tex;

	if (draw_batch_verts == NULL) {
		if (draw_vb_index + DRAW_BATCH_QUADS > DRAW_VB_QUADS) {
			gpu_execute_and_wait();
			draw_vb_index = 0;
		}
		draw_batch_verts = (float *)gpu_vertex_buffer_lock(&draw_vbs[gpu_frame_index]) + draw_vb_index * 4 * 8;
	}

	float *vp = draw_batch_verts + draw_batch_count * 4 * 8;
	vp[0]     = x0;
	vp[1]     = y0;
	vp[2]     = u0;
	vp[3]     = v0;
	vp[4]     = r;
	vp[5]     = g;
	vp[6]     = b;
	vp[7]     = a;
	vp += 8;
	vp[0] = x1;
	vp[1] = y1;
	vp[2] = u1;
	vp[3] = v1;
	vp[4] = r;
	vp[5] = g;
	vp[6] = b;
	vp[7] = a;
	vp += 8;
	vp[0] = x2;
	vp[1] = y2;
	vp[2] = u2;
	vp[3] = v2;
	vp[4] = r;
	vp[5] = g;
	vp[6] = b;
	vp[7] = a;
	vp += 8;
	vp[0] = x3;
	vp[1] = y3;
	vp[2] = u3;
	vp[3] = v3;
	vp[4] = r;
	vp[5] = g;
	vp[6] = b;
	vp[7] = a;
	draw_batch_count++;
}

static void _transform_unit(mat3_t w, float ux, float uy, float cpx, float cpy, float cpw, float cph, float *out_nx, float *out_ny) {
	float tx = w.m00 * ux + w.m10 * uy + w.m20;
	float ty = w.m01 * ux + w.m11 * uy + w.m21;
	float tw = w.m02 * ux + w.m12 * uy + w.m22;
	float sx = (tx / tw) * cpw + cpx;
	float sy = (ty / tw) * cph + cpy;
	*out_nx  = sx * 2.0f - 1.0f;
	*out_ny  = -(sy * 2.0f - 1.0f);
}

void draw_begin(gpu_texture_t *target, bool clear, unsigned color) {
	draw_set_color(0xffffffff);
	_draw_current       = target;
	draw_batch_count    = 0;
	draw_batch_pipeline = NULL;
	draw_batch_texture  = NULL;
	if (target == NULL) {
		gpu_begin(NULL, 0, NULL, clear ? GPU_CLEAR_COLOR : GPU_CLEAR_NONE, color, 0.0);
	}
	else {
		gpu_texture_t *targets[1] = {target};
		gpu_begin(targets, 1, NULL, clear ? GPU_CLEAR_COLOR : GPU_CLEAR_NONE, color, 0.0);
	}
}

void draw_end(void) {
	draw_flush();
	gpu_end();
}

void draw_scissor(int x, int y, int width, int height) {
	draw_flush();
	gpu_scissor(x, y, width, height);
}

void draw_viewport(int x, int y, int width, int height) {
	draw_flush();
	gpu_viewport(x, y, width, height);
}

static gpu_pipeline_t *draw_pipeline(gpu_pipeline_t *rt_pipeline, gpu_pipeline_t *fb_pipeline) {
	return draw_custom_pipeline != NULL ? draw_custom_pipeline : _draw_current == NULL ? fb_pipeline : rt_pipeline;
}

void draw_scaled_sub_image(gpu_texture_t *img, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh) {
	bool            r8   = _draw_current != NULL && _draw_current->format == GPU_TEXTURE_FORMAT_R8;
	gpu_pipeline_t *pipe = draw_pipeline(r8 ? &image_r8_pipeline : &image_pipeline, &image_fb_pipeline);

	float r  = _draw_color_r(draw_color) / 255.0f;
	float g  = _draw_color_g(draw_color) / 255.0f;
	float b  = _draw_color_b(draw_color) / 255.0f;
	float a  = _draw_color_a(draw_color) / 255.0f;
	float u0 = sx / img->width, u1 = (sx + sw) / img->width;
	float v0 = sy / img->height, v1 = (sy + sh) / img->height;

	float x0, y0, x1, y1, x2, y2, x3, y3;
	if (!mat3_isnan(draw_transform)) {
		float cpx = (int)dx / vw(), cpy = (int)dy / vh();
		float cpw = (int)dw / vw(), cph = (int)dh / vh();
		_transform_unit(draw_transform, 0, 1, cpx, cpy, cpw, cph, &x0, &y0);
		_transform_unit(draw_transform, 0, 0, cpx, cpy, cpw, cph, &x1, &y1);
		_transform_unit(draw_transform, 1, 0, cpx, cpy, cpw, cph, &x2, &y2);
		_transform_unit(draw_transform, 1, 1, cpx, cpy, cpw, cph, &x3, &y3);
	}
	else {
		float xl = (int)dx / vw(), yt = (int)dy / vh();
		float xr = xl + (int)dw / vw(), yb = yt + (int)dh / vh();
		x0 = x1 = xl * 2.0f - 1.0f;
		x2 = x3 = xr * 2.0f - 1.0f;
		y1 = y2 = -(yt * 2.0f - 1.0f);
		y0 = y3 = -(yb * 2.0f - 1.0f);
	}
	draw_push(pipe, img, x0, y0, u0, v1, x1, y1, u0, v0, x2, y2, u1, v0, x3, y3, u1, v1, r, g, b, a);
}

void draw_scaled_image(gpu_texture_t *tex, float dx, float dy, float dw, float dh) {
	draw_scaled_sub_image(tex, 0, 0, (float)tex->width, (float)tex->height, dx, dy, dw, dh);
}

void draw_sub_image(gpu_texture_t *tex, float sx, float sy, float sw, float sh, float x, float y) {
	draw_scaled_sub_image(tex, sx, sy, sw, sh, x, y, sw, sh);
}

void draw_image(gpu_texture_t *tex, float x, float y) {
	draw_scaled_sub_image(tex, 0, 0, (float)tex->width, (float)tex->height, x, y, (float)tex->width, (float)tex->height);
}

void draw_filled_triangle(float x0, float y0, float x1, float y1, float x2, float y2) {
	gpu_pipeline_t *pipe = draw_pipeline(&tris_pipeline, &tris_fb_pipeline);
	float           r    = _draw_color_r(draw_color) / 255.0f;
	float           g    = _draw_color_g(draw_color) / 255.0f;
	float           b    = _draw_color_b(draw_color) / 255.0f;
	float           a    = _draw_color_a(draw_color) / 255.0f;
	float           nx0 = x0 / vw() * 2.0f - 1.0f, ny0 = -(y0 / vh() * 2.0f - 1.0f);
	float           nx1 = x1 / vw() * 2.0f - 1.0f, ny1 = -(y1 / vh() * 2.0f - 1.0f);
	float           nx2 = x2 / vw() * 2.0f - 1.0f, ny2 = -(y2 / vh() * 2.0f - 1.0f);
	draw_push(pipe, NULL, nx0, ny0, 0, 0, nx1, ny1, 0, 0, nx2, ny2, 0, 0, nx2, ny2, 0, 0, r, g, b, a);
}

void draw_filled_rect(float x, float y, float width, float height) {
	gpu_pipeline_t *pipe = draw_pipeline(&rect_pipeline, &rect_fb_pipeline);
	float           r    = _draw_color_r(draw_color) / 255.0f;
	float           g    = _draw_color_g(draw_color) / 255.0f;
	float           b    = _draw_color_b(draw_color) / 255.0f;
	float           a    = _draw_color_a(draw_color) / 255.0f;
	float           xl = (int)x / vw(), yt = (int)y / vh();
	float           xr = xl + (int)width / vw(), yb = yt + (int)height / vh();
	float           nx_l = xl * 2.0f - 1.0f, nx_r = xr * 2.0f - 1.0f;
	float           ny_t = -(yt * 2.0f - 1.0f), ny_b = -(yb * 2.0f - 1.0f);
	draw_push(pipe, NULL, nx_l, ny_b, 0, 0, nx_l, ny_t, 0, 0, nx_r, ny_t, 0, 0, nx_r, ny_b, 0, 0, r, g, b, a);
}

void draw_rect(float x, float y, float width, float height, float strength) {
	float hs = strength / 2.0f;
	draw_filled_rect(x - hs, y - hs, width + strength, strength);          // Top
	draw_filled_rect(x - hs, y + hs, strength, height - strength);         // Left
	draw_filled_rect(x - hs, y + height - hs, width + strength, strength); // Bottom
	draw_filled_rect(x + width - hs, y + hs, strength, height - strength); // Right
}

void draw_line(float x0, float y0, float x1, float y1, float strength) {
	vec2_t vec;
	if (y1 == y0) {
		vec = (vec2_t){0.0f, -1.0f};
	}
	else {
		vec = (vec2_t){1.0f, -(x1 - x0) / (y1 - y0)};
	}

	float current_length = sqrtf(vec.x * vec.x + vec.y * vec.y);
	if (current_length != 0) {
		float mul = strength / current_length;
		vec.x *= mul;
		vec.y *= mul;
	}

	vec2_t p0 = (vec2_t){x0 + 0.5f * vec.x, y0 + 0.5f * vec.y};
	vec2_t p1 = (vec2_t){x1 + 0.5f * vec.x, y1 + 0.5f * vec.y};
	vec2_t p2 = (vec2_t){p0.x - vec.x, p0.y - vec.y};
	vec2_t p3 = (vec2_t){p1.x - vec.x, p1.y - vec.y};
	draw_filled_triangle(p0.x, p0.y, p1.x, p1.y, p2.x, p2.y);
	draw_filled_triangle(p2.x, p2.y, p1.x, p1.y, p3.x, p3.y);
}

void draw_line_aa(float x0, float y0, float x1, float y1, float strength) {
	draw_line(x0, y0, x1, y1, strength);
	uint32_t _color = draw_color;
	draw_set_color(_draw_color(_draw_color_r(draw_color), _draw_color_g(draw_color), _draw_color_b(draw_color), 150));
	draw_line(x0 + 0.5, y0, x1 + 0.5, y1, strength);
	draw_line(x0 - 0.5, y0, x1 - 0.5, y1, strength);
	draw_line(x0, y0 + 0.5, x1, y1 + 0.5, strength);
	draw_line(x0, y0 - 0.5, x1, y1 - 0.5, strength);
	draw_set_color(_color);
}

#define IRON_TTF_HEADER_ONLY
#include <iron_ttf.c>

typedef struct draw_font_bakedchar {
	uint16_t x0, y0, x1, y1;
	float    xoff, yoff, xadvance;
} draw_font_bakedchar_t;

typedef struct draw_font_aligned_quad {
	float x0, y0, s0, t0; // Top-left
	float x1, y1, s1, t1; // Bottom-right
	float xadvance;
} draw_font_aligned_quad_t;

typedef struct draw_font_image {
	float                  m_size;
	draw_font_bakedchar_t *chars;
	gpu_texture_t         *tex;
	int                    width, height, first_unused_y;
	float                  baseline, descent, line_gap;
} draw_font_image_t;

draw_font_image_t *draw_font_get_image_internal(draw_font_t *font, int size) {
	for (int i = 0; i < font->m_images_len; ++i) {
		if ((int)font->images[i].m_size == size) {
			return &(font->images[i]);
		}
	}
	return NULL;
}

static inline bool draw_prepare_font_load_internal(draw_font_t *font, int size) {
	if (draw_font_get_image_internal(font, size) != NULL) {
		return false; // Nothing to do
	}

	// Resize images array if necessary
	if (font->m_capacity <= font->m_images_len) {
		font->m_capacity = font->m_images_len + 1;
		if (font->images == NULL) {
			font->images = (draw_font_image_t *)malloc(font->m_capacity * sizeof(draw_font_image_t));
		}
		else {
			font->images = (draw_font_image_t *)realloc(font->images, font->m_capacity * sizeof(draw_font_image_t));
		}
	}

	return true;
}

typedef struct draw_font_fit {
	int   count;
	float src[6]; // Font units
	float dst[6];
} draw_font_fit_t;

static void draw_font_fit_init(draw_font_fit_t *fit, iron_ttf_t *f, float scale) {
	fit->count = 0;
	int gx     = iron_ttf_find_glyph(f, 'x');
	int go     = iron_ttf_find_glyph(f, 'o');
	int gh     = iron_ttf_find_glyph(f, 'H');
	int gO     = iron_ttf_find_glyph(f, 'O');
	if (gx == 0 || go == 0 || gh == 0 || gO == 0) {
		return;
	}
	int x0, y0, x1, y1;
	iron_ttf_get_glyph_box(f, gx, &x0, &y0, &x1, &y1);
	float xh = (float)y1;
	iron_ttf_get_glyph_box(f, gh, &x0, &y0, &x1, &y1);
	float cap = (float)y1;
	iron_ttf_get_glyph_box(f, go, &x0, &y0, &x1, &y1);
	float o_bottom = y0 < 0 ? (float)y0 : 0.0f;
	float o_top    = y1 > xh ? (float)y1 : xh;
	iron_ttf_get_glyph_box(f, gO, &x0, &y0, &x1, &y1);
	float o_cap = y1 > cap ? (float)y1 : cap;
	if (xh <= 0.0f || o_top >= cap) {
		return;
	}

	float xh_fit  = floorf(xh * scale + 0.5f);
	float cap_fit = floorf(cap * scale + 0.5f);
	if (xh_fit < 1.0f) {
		xh_fit = 1.0f;
	}
	if (cap_fit <= xh_fit) {
		cap_fit = xh_fit + 1.0f;
	}
	xh_fit /= scale;
	cap_fit /= scale;

	float overshoot = 0.6f / scale;
	fit->src[0]     = o_bottom;
	fit->dst[0]     = -o_bottom < overshoot ? 0.0f : o_bottom;
	fit->src[1]     = 0.0f;
	fit->dst[1]     = 0.0f;
	fit->src[2]     = xh;
	fit->dst[2]     = xh_fit;
	fit->src[3]     = o_top;
	fit->dst[3]     = o_top - xh < overshoot ? xh_fit : xh_fit + (o_top - xh);
	fit->src[4]     = cap;
	fit->dst[4]     = cap_fit;
	fit->src[5]     = o_cap;
	fit->dst[5]     = o_cap - cap < overshoot ? cap_fit : cap_fit + (o_cap - cap);
	fit->count      = 6;
}

static float draw_font_fit_y(draw_font_fit_t *fit, float y) {
	if (fit->count == 0) {
		return y;
	}
	if (y <= fit->src[0]) {
		return y + fit->dst[0] - fit->src[0];
	}
	for (int i = 1; i < fit->count; ++i) {
		if (y <= fit->src[i]) {
			float t = (y - fit->src[i - 1]) / (fit->src[i] - fit->src[i - 1]);
			return fit->dst[i - 1] + t * (fit->dst[i] - fit->dst[i - 1]);
		}
	}
	return y + fit->dst[fit->count - 1] - fit->src[fit->count - 1];
}

static int16_t draw_font_fit_round(draw_font_fit_t *fit, int16_t y) {
	return (int16_t)floorf(draw_font_fit_y(fit, (float)y) + 0.5f);
}

static float draw_font_fit_x(iron_ttf_vertex_t *verts, int num_verts, float scale, float shift, float shift_min, float shift_max, int bx0, int bx1, int iy0,
                             int gh) {
	int            tw         = (int)ceilf((bx1 - bx0) * scale) + 3;
	unsigned char *tmp        = (unsigned char *)malloc(tw * gh);
	float          best_shift = shift;
	float          best       = 0.0f;
	if (tmp == NULL) {
		return shift;
	}
	for (int step = 0; step < 5; ++step) {
		// 0, -1/8, 1/8, -2/8, 2/8
		float offset = ((step + 1) / 2) * (step % 2 == 1 ? -0.125f : 0.125f);
		float sh     = shift + offset;
		sh           = sh < shift_min ? shift_min : sh > shift_max ? shift_max : sh;
		memset(tmp, 0, tw * gh);
		iron_ttf_bitmap_t bm = {tw, gh, tw, tmp};
		iron_ttf_rasterize(&bm, DRAW_FONT_FLATNESS, verts, num_verts, scale, scale, sh, 0.0f, (int)floorf(bx0 * scale + sh), iy0, 1);
		float blur = 0.15f * fabsf(sh - shift) * gh;
		for (int i = 0; i < tw * gh; ++i) {
			float c = tmp[i] / 255.0f;
			blur += c * (1.0f - c);
		}
		if (step == 0 || blur < best - 0.001f) {
			best       = blur;
			best_shift = sh;
		}
	}
	free(tmp);
	return best_shift;
}

static int draw_font_bake_bitmap_arr(unsigned char *data, int offset,       // Font location (use offset=0 for plain .ttf)
                                     float          pixel_height,           // Height of font in pixels
                                     unsigned char *pixels, int pw, int ph, // Bitmap to be filled in
                                     int *chars, int num_chars,             // Characters to bake
                                     draw_font_bakedchar_t *chardata) {
	float      scale;
	int        x, y, bottom_y, i;
	iron_ttf_t f;
	if (!iron_ttf_init(&f, data, offset))
		return -1;
	memset(pixels, 0, pw * ph); // Background of 0 around pixels
	x = y    = 1;
	bottom_y = 1;

	scale = iron_ttf_scale_for_pixel_height(&f, pixel_height);

	draw_font_fit_t fit;
	draw_font_fit_init(&fit, &f, scale);
	draw_font_fit_t no_fit = {0};

	for (i = 0; i < num_chars; ++i) {
		int advance, lsb, x0, y0, x1, y1, gw, gh;
		int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
		int g = iron_ttf_find_glyph(&f, chars[i]);
		iron_ttf_get_hmetrics(&f, g, &advance, &lsb);
		iron_ttf_vertex_t *verts;
		int                num_verts = iron_ttf_get_glyph_shape(&f, g, &verts);
		if (num_verts > 0) {
			iron_ttf_get_glyph_box(&f, g, &bx0, &by0, &bx1, &by1);
		}

		// Whole pixel advance
		float xadvance = floorf(scale * advance);
		if (scale * advance - xadvance > DRAW_FONT_BEARING_LOSS * 2.0f) {
			xadvance += 1.0f;
		}
		float shift     = (xadvance - scale * advance) * 0.5f;
		float shift_min = -DRAW_FONT_BEARING_LOSS;
		float shift_max = DRAW_FONT_BEARING_LOSS + xadvance - scale * advance;
		// Latin metrics do not apply to cjk glyphs
		bool             is_cjk = chars[i] >= 0x2e80;
		draw_font_fit_t *gfit   = is_cjk ? &no_fit : &fit;
		for (int j = 0; j < num_verts; ++j) {
			verts[j].y   = draw_font_fit_round(gfit, verts[j].y);
			verts[j].cy  = draw_font_fit_round(gfit, verts[j].cy);
			verts[j].cy1 = draw_font_fit_round(gfit, verts[j].cy1);
		}
		y0 = (int)floorf(-draw_font_fit_y(gfit, (float)by1) * scale);
		y1 = (int)ceilf(-draw_font_fit_y(gfit, (float)by0) * scale);
		gh = y1 - y0;
		if (!is_cjk && num_verts > 0 && gh > 0) {
			shift = draw_font_fit_x(verts, num_verts, scale, shift, shift_min, shift_max, bx0, bx1, y0, gh);
		}
		x0 = (int)floorf(bx0 * scale + shift);
		x1 = (int)ceilf(bx1 * scale + shift);
		gw = num_verts > 0 ? x1 - x0 : 0;

		if (x + gw + 1 >= pw) {
			y = bottom_y;
			x = 1;
		}
		if (y + gh + 1 >= ph) {
			iron_ttf_free_shape(verts);
			return -i;
		}
		if (gw > 0 && gh > 0) {
			iron_ttf_bitmap_t bm = {gw, gh, pw, pixels + x + y * pw};
			iron_ttf_rasterize(&bm, DRAW_FONT_FLATNESS, verts, num_verts, scale, scale, shift, 0.0f, x0, y0, 1);
		}
		iron_ttf_free_shape(verts);
		chardata[i].x0       = (uint16_t)x;
		chardata[i].y0       = (uint16_t)y;
		chardata[i].x1       = (uint16_t)(x + gw);
		chardata[i].y1       = (uint16_t)(y + gh);
		chardata[i].xadvance = xadvance;
		chardata[i].xoff     = (float)x0;
		chardata[i].yoff     = (float)y0;
		x                    = x + gw + 1;
		if (y + gh + 1 > bottom_y)
			bottom_y = y + gh + 1;
	}

	// Coverage boost
	unsigned char boost[256];
	for (i = 0; i < 256; ++i) {
		boost[i] = (unsigned char)(powf(i / 255.0f, DRAW_FONT_COVERAGE_GAMMA) * 255.0f + 0.5f);
	}
	for (i = 0; i < pw * bottom_y; ++i) {
		pixels[i] = boost[pixels[i]];
	}
	return bottom_y;
}

int draw_font_get_char_index_internal(int char_code);

bool draw_font_load(draw_font_t *font, int size) {
	draw_font_init(font); // Drop images baked before the glyph set changed
	if (!draw_prepare_font_load_internal(font, size)) {
		return true;
	}

	draw_font_image_t *img = &(font->images[font->m_images_len]);
	font->m_images_len += 1;
	int                    width  = 64;
	int                    height = 32;
	draw_font_bakedchar_t *baked  = (draw_font_bakedchar_t *)malloc(draw_font_glyphs->length * sizeof(draw_font_bakedchar_t));
	unsigned char         *pixels = NULL;

	int status = -1;
	while (status <= 0) {
		if (height < width)
			height *= 2;
		else
			width *= 2;
		if (pixels == NULL)
			pixels = (unsigned char *)malloc(width * height);
		else
			pixels = (unsigned char *)realloc(pixels, width * height);
		if (pixels == NULL)
			return false;
		status =
		    draw_font_bake_bitmap_arr(font->blob, font->offset, (float)size, pixels, width, height, draw_font_glyphs->buffer, draw_font_glyphs->length, baked);
	}

	iron_ttf_t info;
	int        ascent, descent, line_gap;
	iron_ttf_init(&info, font->blob, font->offset);
	iron_ttf_get_vmetrics(&info, &ascent, &descent, &line_gap);
	// Glyphs not present in the font draw as '?'
	draw_font_bakedchar_t missing = baked[draw_font_get_char_index_internal('?')];
	for (int i = 0; i < draw_font_glyphs->length; ++i) {
		if (draw_font_glyphs->buffer[i] > 126 && iron_ttf_find_glyph(&info, draw_font_glyphs->buffer[i]) == 0) {
			baked[i] = missing;
		}
	}
	float scale         = iron_ttf_scale_for_pixel_height(&info, (float)size);
	img->m_size         = (float)size;
	img->baseline       = (float)((int)((float)ascent * scale + 0.5f));
	img->descent        = (float)((int)((float)descent * scale + 0.5f));
	img->line_gap       = (float)((int)((float)line_gap * scale + 0.5f));
	img->width          = width;
	img->height         = height;
	img->chars          = baked;
	img->first_unused_y = status;
	img->tex            = (gpu_texture_t *)malloc(sizeof(gpu_texture_t));
	gpu_texture_init_from_bytes(img->tex, pixels, width, height, GPU_TEXTURE_FORMAT_R8, false);
	free(pixels);
	return true;
}

gpu_texture_t *draw_font_get_texture(draw_font_t *font, int size) {
	draw_font_load(font, size);
	draw_font_image_t *img = draw_font_get_image_internal(font, size);
	return img->tex;
}

int draw_font_get_char_index_internal(int char_code) {
	int offset = 0;
	for (int i = 0; i < draw_font_glyph_blocks->length / 2; ++i) {
		int start = draw_font_glyph_blocks->buffer[i * 2];
		int end   = draw_font_glyph_blocks->buffer[i * 2 + 1];
		if (char_code < start) {
			break;
		}
		if (char_code <= end) {
			return offset + char_code - start;
		}
		offset += end - start + 1;
	}
	// Control characters draw as space, missing glyphs as '?'
	int fallback = char_code < ' ' ? ' ' : '?';
	return char_code == fallback ? 0 : draw_font_get_char_index_internal(fallback);
}

bool draw_font_get_baked_quad(draw_font_t *font, int size, draw_font_aligned_quad_t *q, int char_code, float xpos, float ypos) {
	draw_font_image_t *img        = draw_font_get_image_internal(font, size);
	int                char_index = draw_font_get_char_index_internal(char_code);
	if (char_index >= draw_font_glyphs->length) {
		return false;
	}
	float                 ipw     = 1.0f / (float)img->width;
	float                 iph     = 1.0f / (float)img->height;
	draw_font_bakedchar_t b       = img->chars[char_index];
	int                   round_x = (int)(xpos + b.xoff + 0.5);
	int                   round_y = (int)(ypos + b.yoff + 0.5);

	q->x0 = (float)round_x;
	q->y0 = (float)round_y;
	q->x1 = (float)round_x + b.x1 - b.x0;
	q->y1 = (float)round_y + b.y1 - b.y0;

	q->s0 = b.x0 * ipw;
	q->t0 = b.y0 * iph;
	q->s1 = b.x1 * ipw;
	q->t1 = b.y1 * iph;

	q->xadvance = b.xadvance;

	return true;
}

void draw_string(const char *text, float x, float y) {
	draw_font_load(draw_font, draw_font_size);
	draw_font_image_t       *img  = draw_font_get_image_internal(draw_font, draw_font_size);
	float                    xpos = x;
	float                    ypos = y + img->baseline;
	draw_font_aligned_quad_t q;

	gpu_pipeline_t *pipe = draw_pipeline(&text_pipeline, &text_fb_pipeline);
	float           r    = _draw_color_r(draw_color) / 255.0f;
	float           g    = _draw_color_g(draw_color) / 255.0f;
	float           b    = _draw_color_b(draw_color) / 255.0f;
	float           a    = _draw_color_a(draw_color) / 255.0f;

	for (int i = 0; text[i] != 0;) {
		int l         = 0;
		int codepoint = string_utf8_decode(&text[i], &l);
		i += l;

		if (draw_font_get_baked_quad(draw_font, draw_font_size, &q, codepoint, xpos, ypos)) {
			xpos += q.xadvance;
			float cpx = (int)q.x0 / vw(), cpy = (int)q.y0 / vh();
			float cpw = (int)(q.x1 - q.x0) / vw(), cph = (q.y1 - q.y0) / vh();
			float nx_l = cpx * 2.0f - 1.0f, nx_r = (cpx + cpw) * 2.0f - 1.0f;
			float ny_t = -(cpy * 2.0f - 1.0f), ny_b = -((cpy + cph) * 2.0f - 1.0f);
			draw_push(pipe, img->tex, nx_l, ny_b, q.s0, q.t1, nx_l, ny_t, q.s0, q.t0, nx_r, ny_t, q.s1, q.t0, nx_r, ny_b, q.s1, q.t1, r, g, b, a);
		}
	}
}

void draw_font_init(draw_font_t *font) {
	if (draw_font_glyphs == NULL) {
		draw_font_init_glyphs(32, 127);
	}

	if (font->glyphs_version != draw_glyphs_version) {
		font->glyphs_version = draw_glyphs_version;
		font->blob           = font->buf->buffer;
		font->images         = NULL;
		font->m_images_len   = 0;
		font->m_capacity     = 0;
		font->offset         = iron_ttf_get_font_offset(font->blob, font->index);
		if (font->offset == -1) {
			font->offset = iron_ttf_get_font_offset(font->blob, 0);
		}
	}
}

void draw_font_destroy(draw_font_t *font) {
	font->buf = NULL;
}

void draw_font_13(draw_font_t *font) {
	if (draw_font_glyphs == NULL) {
		draw_font_init_glyphs(32, 127);
	}

	font->blob           = font->buf->buffer;
	font->images         = NULL;
	font->m_images_len   = 0;
	font->m_capacity     = 0;
	font->offset         = 0;
	font->glyphs_version = draw_glyphs_version; // Keep the baked image in draw_font_init
	draw_prepare_font_load_internal(font, 13);

	draw_font_image_t *img = &(font->images[font->m_images_len]);
	font->m_images_len += 1;
	img->m_size         = 13;
	img->baseline       = 0; // 10
	img->descent        = 0;
	img->line_gap       = 0;
	img->width          = 128;
	img->height         = 128;
	img->first_unused_y = 0;
	img->tex            = (gpu_texture_t *)malloc(sizeof(gpu_texture_t));
	gpu_texture_init_from_bytes(img->tex, (void *)iron_font_13_pixels, 128, 128, GPU_TEXTURE_FORMAT_R8, false);

	draw_font_bakedchar_t *baked = (draw_font_bakedchar_t *)malloc(95 * sizeof(draw_font_bakedchar_t));
	for (int i = 0; i < 95; ++i) {
		baked[i].x0       = iron_font_13_x0[i];
		baked[i].x1       = iron_font_13_x1[i];
		baked[i].y0       = iron_font_13_y0[i];
		baked[i].y1       = iron_font_13_y1[i];
		baked[i].xoff     = iron_font_13_xoff[i];
		baked[i].yoff     = iron_font_13_yoff[i];
		baked[i].xadvance = iron_font_13_xadvance[i];
	}
	img->chars = baked;
}

void draw_font_init_glyphs(int from, int to) {

	draw_font_glyphs = i32_array_create(to - from);
	for (int i = from; i < to; ++i) {
		draw_font_glyphs->buffer[i - from] = i;
	}
	draw_font_glyph_blocks            = i32_array_create(2);
	draw_font_glyph_blocks->buffer[0] = from;
	draw_font_glyph_blocks->buffer[1] = to - 1;
	draw_glyphs_version++;
}

bool draw_font_has_glyph(int glyph) {
	return i32_array_index_of(draw_font_glyphs, glyph) > -1;
}

void draw_font_build_glyphs() {
	i32_array_sort(draw_font_glyphs, NULL);

	int blocks    = 1;
	int next_char = draw_font_glyphs->buffer[0] + 1;
	int pos       = 1;
	while (pos < draw_font_glyphs->length) {
		if (draw_font_glyphs->buffer[pos] != next_char) {
			++blocks;
			next_char = draw_font_glyphs->buffer[pos] + 1;
		}
		else {
			++next_char;
		}
		++pos;
	}

	draw_font_glyph_blocks = i32_array_create(2 * blocks);

	draw_font_glyph_blocks->buffer[0] = draw_font_glyphs->buffer[0];
	next_char                         = draw_font_glyphs->buffer[0] + 1;
	pos                               = 1;
	for (int i = 1; i < draw_font_glyphs->length; ++i) {
		if (draw_font_glyphs->buffer[i] != next_char) {
			draw_font_glyph_blocks->buffer[pos * 2 - 1] = draw_font_glyphs->buffer[i - 1];
			draw_font_glyph_blocks->buffer[pos * 2]     = draw_font_glyphs->buffer[i];
			++pos;
			next_char = draw_font_glyphs->buffer[i] + 1;
		}
		else {
			++next_char;
		}
	}
	draw_font_glyph_blocks->buffer[blocks * 2 - 1] = draw_font_glyphs->buffer[draw_font_glyphs->length - 1];
	draw_glyphs_version++;
}

void draw_font_add_glyph(int glyph) {
	i32_array_push(draw_font_glyphs, glyph);
	draw_font_build_glyphs();
}

int draw_font_count(draw_font_t *font) {
	return iron_ttf_get_number_of_fonts(font->blob);
}

int draw_font_height(draw_font_t *font, int font_size) {
	draw_font_load(font, font_size);
	return (int)draw_font_get_image_internal(font, font_size)->m_size;
}

float draw_font_get_char_width_internal(draw_font_image_t *img, int char_index) {
	int i = draw_font_get_char_index_internal(char_index);
	return img->chars[i].xadvance;
}

float draw_sub_string_width(draw_font_t *font, int font_size, const char *text, int start, int end) {
	draw_font_load(font, font_size);
	draw_font_image_t *img   = draw_font_get_image_internal(font, font_size);
	float              width = 0.0;
	int                i     = start;
	while (i < end && ((unsigned char)text[i] & 0xc0) == 0x80) {
		++i; // Range starts inside of a multi-byte character
	}
	while (i < end && text[i] != '\0') {
		int l         = 0;
		int codepoint = string_utf8_decode(&text[i], &l);
		i += l > 0 ? l : 1;
		width += draw_font_get_char_width_internal(img, codepoint);
	}
	return width;
}

int draw_string_width(draw_font_t *font, int font_size, const char *text) {
	return (int)draw_sub_string_width(font, font_size, text, 0, (int)strlen(text));
}

void draw_set_color(uint32_t color) {
	draw_color = color;
}

uint32_t draw_get_color() {
	return draw_color;
}

void draw_set_pipeline(gpu_pipeline_t *pipeline) {
	draw_flush();
	draw_custom_pipeline = pipeline;
}

void draw_set_transform(mat3_t matrix) {
	draw_transform = matrix;
}

bool draw_set_font(draw_font_t *font, int size) {
	draw_font      = font;
	draw_font_size = size;
	return draw_font_load(font, size);
}

void draw_filled_circle(float cx, float cy, float radius, int segments) {
	if (segments <= 0) {
		segments = (int)floor(10 * sqrtf(radius));
	}
	float theta = 2.0 * (float)IRON_PI / segments;
	float c     = cosf(theta);
	float s     = sinf(theta);
	float x     = radius;
	float y     = 0.0;
	for (int n = 0; n < segments; ++n) {
		float px = x + cx;
		float py = y + cy;
		float t  = x;
		x        = c * x - s * y;
		y        = c * y + s * t;
		draw_filled_triangle(px, py, x + cx, y + cy, cx, cy);
	}
}

void draw_inner_line(float x1, float y1, float x2, float y2, float strength) {
	int side = y2 > y1 ? 1 : 0;
	if (y2 == y1) {
		side = x2 - x1 > 0 ? 1 : 0;
	}
	vec2_t vec;
	if (y2 == y1) {
		vec = (vec2_t){0, -1};
	}
	else {
		vec = (vec2_t){1, -(x2 - x1) / (y2 - y1)};
	}
	vec       = vec2_set_len(vec, strength);
	vec2_t p1 = {x1 + side * vec.x, y1 + side * vec.y};
	vec2_t p2 = {x2 + side * vec.x, y2 + side * vec.y};
	vec2_t p3 = vec2_sub(p1, vec);
	vec2_t p4 = vec2_sub(p2, vec);
	draw_filled_triangle(p1.x, p1.y, p2.x, p2.y, p3.x, p3.y);
	draw_filled_triangle(p3.x, p3.y, p2.x, p2.y, p4.x, p4.y);
}

void draw_circle(float cx, float cy, float radius, int segments, float strength) {
	radius += strength / 2;
	if (segments <= 0) {
		segments = (int)floor(10 * sqrtf(radius));
	}
	float theta = 2 * (float)IRON_PI / segments;
	float c     = cosf(theta);
	float s     = sinf(theta);
	float x     = radius;
	float y     = 0.0;
	for (int n = 0; n < segments; ++n) {
		float px = x + cx;
		float py = y + cy;
		float t  = x;
		x        = c * x - s * y;
		y        = c * y + s * t;
		draw_inner_line(x + cx, y + cy, px, py, strength);
	}
}

void draw_calculate_cubic_bezier_point(float t, float *x, float *y, float *out) {
	float u   = 1 - t;
	float tt  = t * t;
	float uu  = u * u;
	float uuu = uu * u;
	float ttt = tt * t;
	// first term
	out[0] = uuu * x[0];
	out[1] = uuu * y[0];
	// second term
	out[0] += 3 * uu * t * x[1];
	out[1] += 3 * uu * t * y[1];
	// third term
	out[0] += 3 * u * tt * x[2];
	out[1] += 3 * u * tt * y[2];
	// fourth term
	out[0] += ttt * x[3];
	out[1] += ttt * y[3];
}

void draw_cubic_bezier(f32_array_t *xa, f32_array_t *ya, int segments, float strength) {
	float *x = xa->buffer;
	float *y = ya->buffer;
	float  q0[2];
	float  q1[2];
	draw_calculate_cubic_bezier_point(0, x, y, q0);

	for (int i = 1; i < (segments + 1); ++i) {
		float t = (float)i / segments;
		draw_calculate_cubic_bezier_point(t, x, y, q1);
		draw_line(q0[0], q0[1], q1[0], q1[1], strength);
		q0[0] = q1[0];
		q0[1] = q1[1];
	}
}
