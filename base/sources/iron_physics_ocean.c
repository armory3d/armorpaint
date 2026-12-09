#ifdef WITH_PHYSICS

#include "iron_gpu.h"
#include "iron_physics.h"
#include "iron_system.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

buffer_t *iron_load_blob(char *file);
void      iron_delete_blob(buffer_t *buffer);

enum {
	OCEAN_PIPE_H0,
	OCEAN_PIPE_SPECTRUM,
	OCEAN_PIPE_FFT,
	OCEAN_PIPE_WAKE,
	OCEAN_PIPE_PACK,
	OCEAN_PIPE_PHYS,
	OCEAN_PIPES
};

typedef struct {
	float p0[4]; // N, patch_size, time, wind_speed
	float p1[4]; // wind_dir_x, wind_dir_y, amplitude, choppiness
	float p2[4]; // stage_or_axis, sub_size_or_dt, damping, foam_scale
	float p3[4]; // ocean_min_x, ocean_min_y, ocean_size_x, ocean_size_y
	float p4[4]; // ocean_z, body_count, seed, shore_depth
	float p5[4]; // alignment, wake_strength, phys_res, flags
} ocean_gpu_constants_t;

typedef struct {
	gpu_texture_t h0;
	gpu_texture_t spec_a;
	gpu_texture_t spec_b;
	gpu_texture_t fft_tmp;
	gpu_texture_t wake[2];
	gpu_texture_t wake_cache;
	gpu_texture_t depth_tex;
	gpu_texture_t bodies_tex;
	gpu_texture_t shade;
	gpu_texture_t phys;
	int           has_wake_cache;
	int           has_depth_tex;
	int           has_bodies_tex;
} ocean_gpu_t;

static gpu_compute_pipeline_t ocean_pipes[OCEAN_PIPES];
static int                    ocean_pipes_state = 0; // 0 = unloaded, 1 = ready, 2 = failed

static bool ocean_load_pipes(void) {
	if (ocean_pipes_state != 0) {
		return ocean_pipes_state == 1;
	}
	const char *names[OCEAN_PIPES] = {"ocean_h0", "ocean_spectrum", "ocean_fft", "ocean_wake", "ocean_pack", "ocean_phys"};
	ocean_pipes_state              = 1;
	for (int i = 0; i < OCEAN_PIPES; ++i) {
		char path[512];
		snprintf(path, sizeof(path), "%s%s%s", data_path(), names[i], sys_shader_ext());
		buffer_t *shader = iron_load_blob(path);
		if (shader == NULL || !gpu_compute_pipeline_init(&ocean_pipes[i], shader->buffer, (int)shader->length)) {
			iron_log("Physics ocean: could not load compute shader %s", path);
			ocean_pipes_state = 2;
		}
		if (shader != NULL) {
			iron_delete_blob(shader);
		}
	}
	return ocean_pipes_state == 1;
}

static void ocean_dispatch(int pipe, gpu_texture_t *dst, gpu_texture_t *t1, gpu_texture_t *t2, gpu_texture_t *t3, gpu_texture_t *t4,
                           const ocean_gpu_constants_t *c) {
	gpu_compute_set_pipeline(&ocean_pipes[pipe]);
	gpu_compute_set_texture(0, dst);
	if (t1 != NULL) {
		gpu_compute_set_texture(1, t1);
	}
	if (t2 != NULL) {
		gpu_compute_set_texture(2, t2);
	}
	if (t3 != NULL) {
		gpu_compute_set_texture(3, t3);
	}
	if (t4 != NULL) {
		gpu_compute_set_texture(4, t4);
	}
	gpu_compute_set_constants(c, sizeof(*c));
	gpu_compute_dispatch(dst->width, dst->height);
}

static void ocean_fill_constants(physics_ocean_t *o, ocean_gpu_constants_t *c, float time) {
	float wx = o->wind_dir_x;
	float wy = o->wind_dir_y;
	float ws = o->wind_speed;
	if (physics_field_any(1)) {
		vec4_t center = {o->min_x + o->size_x * 0.5f, o->min_y + o->size_y * 0.5f, o->base_z, 1.0f};
		vec4_t fw     = physics_field_wind(center);
		float  vx     = wx * ws + fw.x;
		float  vy     = wy * ws + fw.y;
		float  len    = sqrtf(vx * vx + vy * vy);
		if (len > 1e-4f) {
			wx = vx / len;
			wy = vy / len;
			ws = len;
		}
	}
	float wlen = sqrtf(wx * wx + wy * wy);
	if (wlen > 1e-4f) {
		wx /= wlen;
		wy /= wlen;
	}
	else {
		wx = 1.0f;
		wy = 0.0f;
	}

	c->p0[0] = (float)o->res;
	c->p0[1] = o->patch_size;
	c->p0[2] = time;
	c->p0[3] = ws;

	c->p1[0] = wx;
	c->p1[1] = wy;
	c->p1[2] = o->amplitude;
	c->p1[3] = o->choppiness;

	c->p2[0] = 0.0f;
	c->p2[1] = 0.0f;
	c->p2[2] = o->damping;
	c->p2[3] = o->foam_scale;

	c->p3[0] = o->min_x;
	c->p3[1] = o->min_y;
	c->p3[2] = o->size_x;
	c->p3[3] = o->size_y;

	c->p4[0] = o->base_z;
	c->p4[1] = (float)o->body_count;
	c->p4[2] = (float)o->seed;
	c->p4[3] = o->shore_depth;

	c->p5[0] = o->alignment;
	c->p5[1] = o->wake_strength;
	c->p5[2] = (float)o->phys_res;
	c->p5[3] = (float)(o->has_depth ? 2 : 0);
}

static bool ocean_gpu_create(physics_ocean_t *o) {
	if (gpu_in_use || !ocean_load_pipes()) {
		return false;
	}
	ocean_gpu_t *g = calloc(1, sizeof(ocean_gpu_t));
	gpu_render_target_init(&g->h0, o->res, o->res, GPU_TEXTURE_FORMAT_RGBA128);
	gpu_render_target_init(&g->spec_a, o->res, o->res, GPU_TEXTURE_FORMAT_RGBA128);
	gpu_render_target_init(&g->spec_b, o->res, o->res, GPU_TEXTURE_FORMAT_RGBA128);
	gpu_render_target_init(&g->fft_tmp, o->res, o->res, GPU_TEXTURE_FORMAT_RGBA128);
	gpu_render_target_init(&g->wake[0], o->wake_res, o->wake_res, GPU_TEXTURE_FORMAT_RGBA128);
	gpu_render_target_init(&g->wake[1], o->wake_res, o->wake_res, GPU_TEXTURE_FORMAT_RGBA128);
	gpu_render_target_init(&g->shade, o->res, o->res, GPU_TEXTURE_FORMAT_RGBA64);
	gpu_render_target_init(&g->phys, o->phys_res, o->phys_res, GPU_TEXTURE_FORMAT_RGBA128);

	// Clear initial wake state to zero
	for (int i = 0; i < 2; ++i) {
		gpu_texture_t *rt = &g->wake[i];
		gpu_begin(&rt, 1, NULL, GPU_CLEAR_COLOR, 0x00000000, 0.0f);
		gpu_end();
	}

	// Default dummy 1x1 depth and 64x4 bodies textures so compute bindings are always valid
	float dummy_depth = 100.0f;
	gpu_texture_init_from_bytes(&g->depth_tex, &dummy_depth, 1, 1, GPU_TEXTURE_FORMAT_R32, false);
	g->has_depth_tex = 1;

	float zero_bodies[PHYSICS_OCEAN_MAX_BODIES * 16];
	memset(zero_bodies, 0, sizeof(zero_bodies));
	gpu_texture_init_from_bytes(&g->bodies_tex, zero_bodies, PHYSICS_OCEAN_MAX_BODIES, 4, GPU_TEXTURE_FORMAT_RGBA128, false);
	g->has_bodies_tex = 1;

	o->gpu      = g;
	o->h0_dirty = 1;
	o->wake_cur = 0;
	return true;
}

static void ocean_gpu_destroy(physics_ocean_t *o) {
	ocean_gpu_t *g = o->gpu;
	if (g == NULL) {
		return;
	}
	gpu_texture_destroy(&g->h0);
	gpu_texture_destroy(&g->spec_a);
	gpu_texture_destroy(&g->spec_b);
	gpu_texture_destroy(&g->fft_tmp);
	gpu_texture_destroy(&g->wake[0]);
	gpu_texture_destroy(&g->wake[1]);
	if (g->has_wake_cache) {
		gpu_texture_destroy(&g->wake_cache);
	}
	if (g->has_depth_tex) {
		gpu_texture_destroy(&g->depth_tex);
	}
	if (g->has_bodies_tex) {
		gpu_texture_destroy(&g->bodies_tex);
	}
	gpu_texture_destroy(&g->shade);
	gpu_texture_destroy(&g->phys);
	free(g);
	o->gpu = NULL;
}

// 2D Stockham auto-sort radix-2 IFFT; 2*log2(N) is always even, so result lands back in field
static void ocean_gpu_fft2d(physics_ocean_t *o, gpu_texture_t *field, ocean_gpu_constants_t *c) {
	ocean_gpu_t   *g    = o->gpu;
	gpu_texture_t *a    = field;
	gpu_texture_t *b    = &g->fft_tmp;
	int            n    = o->res;
	for (int axis = 0; axis < 2; ++axis) {
		c->p2[0] = (float)axis;
		for (int p = 1; p < n; p *= 2) {
			c->p2[1] = (float)p;
			ocean_dispatch(OCEAN_PIPE_FFT, b, a, NULL, NULL, NULL, c);
			gpu_texture_t *t = a;
			a                = b;
			b                = t;
		}
	}
}

static void ocean_gpu_update_depth(physics_ocean_t *o) {
	ocean_gpu_t *g = o->gpu;
	int          n = o->wake_res;
	int          any_shallow = 0;
	for (int y = 0; y < n; ++y) {
		float wy = o->min_y + ((float)y + 0.5f) / (float)n * o->size_y;
		for (int x = 0; x < n; ++x) {
			float wx = o->min_x + ((float)x + 0.5f) / (float)n * o->size_x;
			float d  = 100.0f;
			if (physics_static_depth(wx, wy, o->base_z, &d)) {
				if (d < o->shore_depth * 2.0f) {
					any_shallow = 1;
				}
			}
			o->depth[y * n + x] = d;
		}
	}
	o->has_depth = any_shallow;
	if (g->has_depth_tex) {
		gpu_texture_destroy(&g->depth_tex);
	}
	gpu_texture_init_from_bytes(&g->depth_tex, o->depth, n, n, GPU_TEXTURE_FORMAT_R32, false);
	g->has_depth_tex = 1;
}

static void ocean_gpu_run_spectral(physics_ocean_t *o, ocean_gpu_constants_t *c) {
	ocean_gpu_t *g = o->gpu;
	if (o->h0_dirty) {
		ocean_dispatch(OCEAN_PIPE_H0, &g->h0, NULL, NULL, NULL, NULL, c);
		o->h0_dirty = 0;
	}
	// Pass 0: (h, Dx)
	c->p2[0] = 0.0f;
	ocean_dispatch(OCEAN_PIPE_SPECTRUM, &g->spec_a, &g->h0, NULL, NULL, NULL, c);
	ocean_gpu_fft2d(o, &g->spec_a, c);

	// Pass 1: (Dy, vz)
	c->p2[0] = 1.0f;
	ocean_dispatch(OCEAN_PIPE_SPECTRUM, &g->spec_b, &g->h0, NULL, NULL, NULL, c);
	ocean_gpu_fft2d(o, &g->spec_b, c);
}

static void ocean_gpu_read_phys(physics_ocean_t *o, gpu_texture_t *wake_tex, ocean_gpu_constants_t *c, float dt) {
	ocean_gpu_t *g = o->gpu;
	c->p2[1]       = dt > 1e-5f ? dt : (1.0f / 24.0f);
	c->p5[3]       = (float)(o->has_depth ? 2 : 0);
	ocean_dispatch(OCEAN_PIPE_PACK, &g->shade, &g->spec_a, &g->spec_b, wake_tex, &g->depth_tex, c);
	ocean_dispatch(OCEAN_PIPE_PHYS, &g->phys, &g->spec_a, &g->spec_b, wake_tex, &g->depth_tex, c);

	int count = o->phys_res * o->phys_res * 4;
	memcpy(o->prev_disp, o->disp, sizeof(float) * count);
	gpu_get_render_target_pixels(&g->phys, (uint8_t *)o->disp);
	o->last_dt = dt > 1e-5f ? dt : (1.0f / 24.0f);
}

static int ocean_clamp_pow2(int res) {
	if (res <= 64) {
		return 64;
	}
	if (res <= 128) {
		return 128;
	}
	return 256;
}

physics_ocean_t *physics_ocean_create(int res, float min_x, float min_y, float size_x, float size_y, float base_z) {
	physics_ocean_t *o = calloc(1, sizeof(physics_ocean_t));
	o->res             = ocean_clamp_pow2(res);
	o->wake_res        = 128;
	o->phys_res        = o->res < 128 ? o->res : 128;
	o->min_x           = min_x;
	o->min_y           = min_y;
	o->size_x          = size_x > 1e-4f ? size_x : 1.0f;
	o->size_y          = size_y > 1e-4f ? size_y : 1.0f;
	o->base_z          = base_z;

	float span       = fmaxf(o->size_x, o->size_y);
	o->patch_size    = span;
	o->wind_speed    = 6.0f;
	o->wind_dir_x    = 1.0f;
	o->wind_dir_y    = 0.35f;
	o->amplitude     = 1.0f;
	o->choppiness    = 1.1f;
	o->alignment     = 2.0f;
	o->damping       = 0.8f;
	o->foam_scale    = 2.2f;
	o->wake_strength = 1.0f;
	o->buoyancy      = 2.0f;
	o->shore_depth   = fmaxf(span * 0.05f, 0.15f);
	o->seed          = 1;
	o->last_dt       = 1.0f / 24.0f;
	o->h0_dirty      = 1;

	int pcount       = o->phys_res * o->phys_res * 4;
	o->disp          = calloc(pcount, sizeof(float));
	o->prev_disp     = calloc(pcount, sizeof(float));
	o->depth         = calloc(o->wake_res * o->wake_res, sizeof(float));
	o->collider_version = physics_collider_version() - 1;
	return o;
}

void physics_ocean_destroy(physics_ocean_t *o) {
	if (o == NULL) {
		return;
	}
	if (physics_get_ocean() == o) {
		physics_set_ocean(NULL);
	}
	ocean_gpu_destroy(o);
	free(o->disp);
	free(o->prev_disp);
	free(o->depth);
	free(o);
}

void physics_ocean_reset_bodies(physics_ocean_t *o) {
	if (o == NULL) {
		return;
	}
	o->body_count = physics_collect_ocean_bodies(o->body_rows, PHYSICS_OCEAN_MAX_BODIES);
}

void physics_ocean_add_body(physics_ocean_t *o, vec4_t pos, vec4_t half, quat_t rot, vec4_t vel, int is_box) {
	if (o == NULL || o->body_count >= PHYSICS_OCEAN_MAX_BODIES) {
		return;
	}
	// Layout matches 64x4 RGBA128 texture: row r is at offset r * PHYSICS_OCEAN_MAX_BODIES * 4
	int   b    = o->body_count++;
	int   s    = PHYSICS_OCEAN_MAX_BODIES * 4;
	float *r0  = &o->body_rows[0 * s + b * 4];
	float *r1  = &o->body_rows[1 * s + b * 4];
	float *r2  = &o->body_rows[2 * s + b * 4];
	float *r3  = &o->body_rows[3 * s + b * 4];
	r0[0]      = pos.x;
	r0[1]      = pos.y;
	r0[2]      = pos.z;
	r0[3]      = is_box ? 1.0f : 0.0f;
	r1[0]      = half.x;
	r1[1]      = half.y;
	r1[2]      = half.z;
	r1[3]      = 0.0f;
	r2[0]      = rot.x;
	r2[1]      = rot.y;
	r2[2]      = rot.z;
	r2[3]      = rot.w;
	r3[0]      = vel.x;
	r3[1]      = vel.y;
	r3[2]      = vel.z;
	r3[3]      = sqrtf(vel.x * vel.x + vel.y * vel.y + vel.z * vel.z);
}

void physics_ocean_step(physics_ocean_t *o, float dt, float time) {
	if (o == NULL || o->failed || gpu_in_use) {
		return;
	}
	if (o->gpu == NULL && !ocean_gpu_create(o)) {
		o->failed = 1;
		return;
	}
	ocean_gpu_t *g = o->gpu;
	o->time        = time;

	if (o->collider_version != physics_collider_version()) {
		o->collider_version = physics_collider_version();
		ocean_gpu_update_depth(o);
	}

	// Re-upload body records only when bodies exist
	if (o->body_count > 0) {
		if (g->has_bodies_tex) {
			gpu_texture_destroy(&g->bodies_tex);
		}
		gpu_texture_init_from_bytes(&g->bodies_tex, o->body_rows, PHYSICS_OCEAN_MAX_BODIES, 4, GPU_TEXTURE_FORMAT_RGBA128, false);
		g->has_bodies_tex = 1;
	}

	// If a dynamic Wind field is active, regenerate H0 cleanly when wind changes
	if (physics_field_any(1)) {
		o->h0_dirty = 1;
	}

	ocean_gpu_constants_t c;
	ocean_fill_constants(o, &c, time);
	ocean_gpu_run_spectral(o, &c);

	// 2D interactive wake PDE (4 substeps per frame for smooth Kelvin wakes & splashes)
	if (dt > 0.0f) {
		const int substeps = 4;
		float     h        = dt / (float)substeps;
		for (int s = 0; s < substeps; ++s) {
			int next = 1 - o->wake_cur;
			c.p2[1]  = h;
			c.p5[3]  = (float)((s == 0 ? 1 : 0) | (o->has_depth ? 2 : 0));
			ocean_dispatch(OCEAN_PIPE_WAKE, &g->wake[next], &g->wake[o->wake_cur], &g->spec_a, &g->depth_tex, &g->bodies_tex, &c);
			o->wake_cur = next;
		}
	}

	ocean_gpu_read_phys(o, &g->wake[o->wake_cur], &c, dt > 0.0f ? dt / 4.0f : (1.0f / 24.0f));
}

// Quantizes interactive wake (eta, foam) into 4 bytes/texel (64 KB for 128x128) for timeline caching
void physics_ocean_get_wake(physics_ocean_t *o, int16_t *out_eta_foam) {
	if (o == NULL || o->gpu == NULL || out_eta_foam == NULL) {
		return;
	}
	ocean_gpu_t *g   = o->gpu;
	int          n   = o->wake_res * o->wake_res;
	float       *raw = malloc(sizeof(float) * 4 * n);
	gpu_get_render_target_pixels(&g->wake[o->wake_cur], (uint8_t *)raw);
	for (int i = 0; i < n; ++i) {
		float eta  = fminf(fmaxf(raw[i * 4] / 2.0f, -1.0f), 1.0f);
		float foam = fminf(fmaxf(raw[i * 4 + 2], 0.0f), 1.0f);
		out_eta_foam[i * 2]     = (int16_t)(eta * 32767.0f);
		out_eta_foam[i * 2 + 1] = (int16_t)(foam * 32767.0f);
	}
	free(raw);
}

// Restores any cached timeline frame: uploads compact wake delta + re-runs stateless FFT/pack (<0.3 ms)
void physics_ocean_show(physics_ocean_t *o, float time, const int16_t *wake_eta_foam) {
	if (o == NULL || o->failed || gpu_in_use) {
		return;
	}
	if (o->gpu == NULL && !ocean_gpu_create(o)) {
		o->failed = 1;
		return;
	}
	ocean_gpu_t *g = o->gpu;
	o->time        = time;

	int    n   = o->wake_res * o->wake_res;
	float *buf = calloc(4 * n, sizeof(float));
	if (wake_eta_foam != NULL) {
		for (int i = 0; i < n; ++i) {
			float eta      = (float)wake_eta_foam[i * 2] / 32767.0f * 2.0f;
			float foam     = (float)wake_eta_foam[i * 2 + 1] / 32767.0f;
			buf[i * 4]     = eta;
			buf[i * 4 + 1] = eta;
			buf[i * 4 + 2] = foam;
		}
	}
	if (g->has_wake_cache) {
		gpu_texture_destroy(&g->wake_cache);
	}
	gpu_texture_init_from_bytes(&g->wake_cache, buf, o->wake_res, o->wake_res, GPU_TEXTURE_FORMAT_RGBA128, false);
	g->has_wake_cache = 1;
	free(buf);

	ocean_gpu_constants_t c;
	ocean_fill_constants(o, &c, time);
	ocean_gpu_run_spectral(o, &c);
	ocean_gpu_read_phys(o, &g->wake_cache, &c, o->last_dt);
}

int physics_ocean_sample(physics_ocean_t *o, float x, float y, vec4_t *disp, vec4_t *vel) {
	if (o == NULL || o->disp == NULL || o->phys_res < 2) {
		return 0;
	}
	float u = (x - o->min_x) / o->size_x;
	float v = (y - o->min_y) / o->size_y;
	if (u < 0.0f || v < 0.0f || u > 1.0f || v > 1.0f) {
		return 0;
	}
	int   n  = o->phys_res;
	float fx = u * (float)(n - 1);
	float fy = v * (float)(n - 1);
	int   x0 = (int)fx;
	int   y0 = (int)fy;
	if (x0 > n - 2) {
		x0 = n - 2;
	}
	if (y0 > n - 2) {
		y0 = n - 2;
	}
	float tx = fx - (float)x0;
	float ty = fy - (float)y0;

	int    i00 = (y0 * n + x0) * 4;
	int    i10 = (y0 * n + x0 + 1) * 4;
	int    i01 = ((y0 + 1) * n + x0) * 4;
	int    i11 = ((y0 + 1) * n + x0 + 1) * 4;
	float *d   = o->disp;
	float  val[4];
	for (int k = 0; k < 4; ++k) {
		float c0 = d[i00 + k] + (d[i10 + k] - d[i00 + k]) * tx;
		float c1 = d[i01 + k] + (d[i11 + k] - d[i01 + k]) * tx;
		val[k]   = c0 + (c1 - c0) * ty;
	}
	if (disp != NULL) {
		*disp = (vec4_t){val[0], val[1], val[2], 0.0f};
	}
	if (vel != NULL) {
		float *pd    = o->prev_disp;
		float  invdt = o->last_dt > 1e-4f ? 1.0f / o->last_dt : 0.0f;
		float  px0   = pd[i00] + (pd[i10] - pd[i00]) * tx;
		float  px1   = pd[i01] + (pd[i11] - pd[i01]) * tx;
		float  py0   = pd[i00 + 1] + (pd[i10 + 1] - pd[i00 + 1]) * tx;
		float  py1   = pd[i01 + 1] + (pd[i11 + 1] - pd[i01 + 1]) * tx;
		float  vx    = fminf(fmaxf((val[0] - (px0 + (px1 - px0) * ty)) * invdt, -10.0f), 10.0f);
		float  vy    = fminf(fmaxf((val[1] - (py0 + (py1 - py0) * ty)) * invdt, -10.0f), 10.0f);
		*vel         = (vec4_t){vx, vy, val[3], 0.0f};
	}
	return 1;
}

gpu_texture_t *physics_ocean_shade_texture(physics_ocean_t *o) {
	if (o == NULL || o->gpu == NULL) {
		return NULL;
	}
	return &((ocean_gpu_t *)o->gpu)->shade;
}

#endif
