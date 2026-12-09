
#ifdef _FULL
#define _EMISSION
#define _SUBSURFACE
#define _TRANSLUCENCY
#define _ROULETTE
#define _GRAINS
#define _VOLUMES
#define _FOG
#define _DOF
#endif
#define _ENV_SAMPLING
// #define _FAST
#ifndef _FULL
#define _INDIRECT_SKIP_NORMAL
#endif

cbuffer constant_buffer {
	float4   eye; // xyz, frame
	float4x4 inv_vp;
	float4   params0; // envstr, envangle, uvscale, env sampling enabled in bit 0 | grain geometries as a bit per geometry above
	float4   params1; // volume geometries as a bit per geometry, volume count, their geometry indices 5 bits each | matid flag in bit 20, dof
	float4   params2; // fog: linear rgb, density (0 = disabled)
	float4   params3; // focus distance (0 = no focus)
};

bvh     scene;
tex2d   render_target;
tex2d   mytexture0;
tex2d   mytexture1;
tex2d   mytexture2;
tex2d   mytexture_env;
tex2d   mytexture_sobol;
tex2d   mytexture_scramble;
tex2d   mytexture_rank;
tex2d   mytexture_env_cdf;
sampler sampler_linear;

#ifdef _FULL
#ifdef _LOW_SAMPLES
const int SAMPLES = 8;
#else
const int SAMPLES = 64;
#endif
#else
#ifdef _LOW_SAMPLES
const int SAMPLES = 4;
#else
#ifdef _FAST
const int SAMPLES = 16;
#else
const int SAMPLES = 32;
#endif
#endif
#endif

#ifdef _SUBSURFACE
const int DEPTH = 32;
#else
#ifdef _TRANSLUCENCY
const int DEPTH = 16;
#else
#ifdef _FAST
const int DEPTH = 2; // Opaque hits
#else
const int DEPTH = 3; // Opaque hits
#endif
#endif
#endif

// Sample dimensions: aa.xy, [lens.xy], then per bounce: [roulette], select, [select2], dir.xy, [medium.xyz], light.xy
#ifdef _DOF
const int DIM_LENS   = 2;
const int DIM_BOUNCE = 4;
#else
const int DIM_BOUNCE = 2;
#endif
#ifdef _FULL
const int DIM_RR         = 0;
const int DIM_SELECT     = 1;
const int DIM_SELECT2    = 2;
const int DIM_DIR        = 3;
const int DIM_MEDIUM     = 5; // Free flight, scatter.xy
const int DIM_LIGHT      = 6; // Shares scatter.xy, a medium scatter and a surface light sample never happen in the same bounce
const int DIM_PER_BOUNCE = 8;
#else
const int DIM_LIGHT      = 0;
const int DIM_SELECT     = 2;
const int DIM_DIR        = 3;
const int DIM_PER_BOUNCE = 5;
#endif

#ifdef _ROULETTE
const int   rr_start = 2;
const float rr_max   = 0.5;
const float rr_min   = 0.05;
#endif

const float PI      = 3.1415926535;
const float PI2     = 6.283185307;
const float INV_PI  = 0.31830988618;
const float INV_PI2 = 0.15915494309;
const float INV_256 = 0.00390625;
const float INV_S16 = 0.000030518509476;
#ifdef _ENV_SAMPLING
const float PI_SQ2    = 19.739208802;
const int   ENV_CDF_W = 256;
const int   ENV_CDF_H = 128;
const int   ENV_CDF_N = 32768;
const float INV_CDF_W = 0.00390625;
const float INV_CDF_H = 0.0078125;
#endif

#ifdef _FULL
const int RANK_CACHE_DIMS = 24;
#else
const int RANK_CACHE_DIMS = 16;
#endif

struct tangent_basis {
	float3 tangent;
	float3 binormal;
};

struct sampler_cache {
	uint2 scramble;
	uint4 rank;
#ifdef _FULL
	uint2 rank2;
#endif
};

float2 s16_to_f32(uint val) {
	int a = int(val << 16) >> 16;
	int b = int(val) >> 16;
	return float2(float(a), float(b)) * INV_S16;
}

float3 hit_attribute(float3 a0, float3 a1, float3 a2, float2 barycentrics) {
	return a0 + barycentrics.x * (a1 - a0) + barycentrics.y * (a2 - a0);
}

float2 hit_attribute2d(float2 a0, float2 a1, float2 a2, float2 barycentrics) {
	return a0 + barycentrics.x * (a1 - a0) + barycentrics.y * (a2 - a0);
}

uint2 table_texel(int i) {
	int t = (i & 131071) >> 2;
	return uint2(uint(t & 127), uint(t >> 7));
}

uint table_byte(float4 c, int i) {
	int   ch = i & 3;
	float v  = c.a;
	if (ch == 0) {
		v = c.r;
	}
	else if (ch == 1) {
		v = c.g;
	}
	else if (ch == 2) {
		v = c.b;
	}
	return uint(v * 255.0);
}

uint table_word(float4 c) {
	return uint(c.r * 255.0) | (uint(c.g * 255.0) << 8) | (uint(c.b * 255.0) << 16) | (uint(c.a * 255.0) << 24);
}

uint rank_value_at(int pixel_i, int pixel_j, int sample_dimension, int frame) {
	int    i = (sample_dimension & 255) + (((pixel_i + frame * 9) & 127) + ((pixel_j + frame * 11) & 127) * 128) * 8;
	float4 c = mytexture_rank[table_texel(i)];
	return table_byte(c, i);
}

float rand_indexed(int sample_index, int sample_dimension, uint rank_value, uint scramble_value) {
	sample_index               = sample_index & 255;
	sample_dimension           = sample_dimension & 255;
	int    ranked_sample_index = sample_index ^ int(rank_value);
	float4 sobol               = mytexture_sobol[uint2(uint(ranked_sample_index), uint(sample_dimension))];
	int    value               = int(sobol.r * 255.0);
	value                      = value ^ int(scramble_value);
	return (0.5 + float(value)) * INV_256;
}

float2 equirect(float3 normal, float angle) {
	float phi   = acos(clamp(normal.z, -1.0, 1.0));
	float theta = atan2(-normal.y, normal.x) + PI + angle;
	return float2(theta * INV_PI2, phi * INV_PI);
}

tangent_basis create_basis(float3 normal) {
	float s = 1.0;
	if (normal.z < 0.0) {
		s = -1.0;
	}
	float a = -1.0 / (s + normal.z);
	float b = normal.x * normal.y * a;
	tangent_basis result;
	result.tangent  = float3(1.0 + s * normal.x * normal.x * a, s * b, -s * normal.x);
	result.binormal = float3(b, s + normal.y * normal.y * a, -normal.y);
	return result;
}

float3 camera_ray_direction(float2 screen_pos, float3 eye) {
	float4 world = constant_buffer.inv_vp * float4(screen_pos.x, -screen_pos.y, 0.0, 1.0);
	float3 p     = world.xyz / world.w;
	return normalize(p - eye);
}

float3 surface_albedo(float3 base_color, float metalness) {
	return lerp(base_color, float3(0.0, 0.0, 0.0), metalness);
}

float3 surface_specular(float3 base_color, float metalness) {
	return lerp(float3(0.04, 0.04, 0.04), base_color, metalness);
}

float luma(float3 c) {
	return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 srgb_to_linear(float3 c) {
	return c * (c * (c * 0.305306011 + 0.682171111) + 0.012522878);
}

float3 f_schlick(float3 f0, float u) {
	float m  = saturate(1.0 - u);
	float m2 = m * m;
	return f0 + (1.0 - f0) * (m2 * m2 * m);
}

float3 spec_directional_albedo(float3 f0, float ndotv, float roughness) {
	float4 c0   = float4(-1.0, -0.0275, -0.572, 0.022);
	float4 c1   = float4(1.0, 0.0425, 1.04, -0.04);
	float4 r    = c0 * roughness + c1;
	float  a004 = min(r.x * r.x, exp2(-9.28 * ndotv)) * r.x + r.y;
	float2 ab   = float2(-1.04, 1.04) * a004 + r.zw;
	return saturate(f0 * ab.x + ab.y);
}

float smith_lambda(float cos_theta, float alpha2) {
	float c2 = cos_theta * cos_theta;
	return 0.5 * (sqrt(1.0 + alpha2 * (1.0 - c2) / max(c2, 0.0000001)) - 1.0);
}

tangent_basis create_uv_basis_edges(float3 e1, float3 e2, float2 uv0, float2 uv1, float2 uv2, float3 n) {
	float2 d1  = uv1 - uv0;
	float2 d2  = uv2 - uv0;
	float  det = d1.x * d2.y - d2.x * d1.y;
	if (abs(det) > 0.000000000001) {
		float  r  = 1.0 / det;
		float3 tu = (e1 * d2.y - e2 * d1.y) * r;
		float3 tv = (e2 * d1.x - e1 * d2.x) * r;
		float3 t  = tu - n * dot(n, tu);
		float  tl = dot(t, t);
		if (tl > 0.0000000000000001) {
			t        = t * rsqrt(tl);
			float3 b = tv - n * dot(n, tv);
			b        = b - t * dot(t, b);
			float bl = dot(b, b);
			if (bl > 0.0000000000000001) {
				tangent_basis result;
				result.tangent  = t;
				result.binormal = b * rsqrt(bl);
				return result;
			}
		}
	}
	return create_basis(n);
}

// Transforms an object-space normal (covector) to world space using the cofactor (adjugate-transpose)
// of a 3x3 matrix so non-uniformly scaled objects keep exact normals and geometric face orientations.
float3 transform_normal(float3x3 m, float3 n) {
	float3 c0  = m * float3(1.0, 0.0, 0.0);
	float3 c1  = m * float3(0.0, 1.0, 0.0);
	float3 c2  = m * float3(0.0, 0.0, 1.0);
	float3 r0  = cross(c1, c2);
	float3 r1  = cross(c2, c0);
	float3 r2  = cross(c0, c1);
	float  det = dot(c0, r0);
	float3 out = r0 * n.x + r1 * n.y + r2 * n.z;
	if (det < 0.0) {
		out = -out;
	}
	return normalize(out);
}

float3 cos_weighted_direction(float3 tangent, float3 binormal, float3 n, float u1, float u2) {
	float r   = sqrt(u1);
	float phi = PI2 * u2;
	return tangent * (r * cos(phi)) + binormal * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u1));
}

float3 sample_ggx_vndf(float3 ve, float alpha, float u1, float u2) {
	float3 vh    = normalize(float3(alpha * ve.x, alpha * ve.y, ve.z));
	float  lensq = vh.x * vh.x + vh.y * vh.y;
	float3 t1    = float3(1.0, 0.0, 0.0);
	if (lensq > 0.0) {
		t1 = float3(-vh.y, vh.x, 0.0) * rsqrt(lensq);
	}
	float3 t2  = cross(vh, t1);
	float  r   = sqrt(u1);
	float  phi = PI2 * u2;
	float  p1  = r * cos(phi);
	float  p2  = r * sin(phi);
	float  s   = 0.5 * (1.0 + vh.z);
	p2         = (1.0 - s) * sqrt(max(0.0, 1.0 - p1 * p1)) + s * p2;
	float3 nh  = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1.0 - p1 * p1 - p2 * p2)) * vh;
	return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.000001, nh.z)));
}

#ifdef _SUBSURFACE
float fresnel_dielectric(float cos_i, float eta) {
	float sin2_t = eta * eta * (1.0 - cos_i * cos_i);
	if (sin2_t >= 1.0) {
		return 1.0;
	}
	float cos_t = sqrt(1.0 - sin2_t);
	float rs    = (eta * cos_i - cos_t) / (eta * cos_i + cos_t);
	float rp    = (cos_i - eta * cos_t) / (cos_i + eta * cos_t);
	return 0.5 * (rs * rs + rp * rp);
}

float3 refract_dir(float3 i, float3 n, float eta) {
	float c = -dot(i, n);
	float k = 1.0 - eta * eta * (1.0 - c * c);
	if (k < 0.0) {
		return float3(0.0, 0.0, 0.0);
	}
	return i * eta + n * (eta * c - sqrt(k));
}

float3 uniform_sphere(float u1, float u2) {
	float z   = 1.0 - 2.0 * u1;
	float r   = sqrt(max(0.0, 1.0 - z * z));
	float phi = PI2 * u2;
	return float3(r * cos(phi), r * sin(phi), z);
}
#endif

float3 offset_ray(float3 p, float3 ng, float3 dir) {
	if (dot(dir, ng) < 0.0) {
		return p - ng * 0.0001;
	}
	return p + ng * 0.0001;
}

sampler_cache init_sampler(uint2 pixel_coord, int frame) {
	int pixel_i = (int(pixel_coord.x) + frame * 9) & 127;
	int pixel_j = (int(pixel_coord.y) + frame * 11) & 127;
	int base    = (pixel_i + pixel_j * 128) * 8;

	sampler_cache cache;
	cache.scramble = uint2(table_word(mytexture_scramble[table_texel(base)]), table_word(mytexture_scramble[table_texel(base + 4)]));
	cache.rank     = uint4(table_word(mytexture_rank[table_texel(base)]), table_word(mytexture_rank[table_texel(base + 4)]),
	                       table_word(mytexture_rank[table_texel(base + 8)]), table_word(mytexture_rank[table_texel(base + 12)]));
#ifdef _FULL
	cache.rank2    = uint2(table_word(mytexture_rank[table_texel(base + 16)]), table_word(mytexture_rank[table_texel(base + 20)]));
#endif
	return cache;
}

float rnd(uint2 pixel_coord, int sample_index, int dim, sampler_cache cache, int frame) {
	int  k             = dim & 7;
	uint scramble_word = cache.scramble.y;
	if (k < 4) {
		scramble_word = cache.scramble.x;
	}
	uint scramble_value = (scramble_word >> ((k & 3) * 8)) & 255;

	uint rank_value;
#ifdef _FULL
	if (dim < RANK_CACHE_DIMS) {
#endif
		int  slot   = dim >> 2;
		uint packed = cache.rank.w;
		if (slot == 0) {
			packed = cache.rank.x;
		}
		else if (slot == 1) {
			packed = cache.rank.y;
		}
		else if (slot == 2) {
			packed = cache.rank.z;
		}
#ifdef _FULL
		else if (slot == 4) {
			packed = cache.rank2.x;
		}
		else if (slot == 5) {
			packed = cache.rank2.y;
		}
#endif
		rank_value = (packed >> ((dim & 3) * 8)) & 255;
#ifdef _FULL
	}
	else {
		rank_value = rank_value_at(int(pixel_coord.x), int(pixel_coord.y), dim, frame);
	}
#endif
	return rand_indexed(sample_index, dim, rank_value, scramble_value);
}

#ifdef _DOF
float4 lens_focus() {
	float3 fwd = camera_ray_direction(float2(0.0, 0.0), constant_buffer.eye.xyz);
	if (constant_buffer.params1.w == 0.0) {
		return float4(fwd, 0.0);
	}
	return float4(fwd, constant_buffer.params3.x);
}

ray camera_ray(uint2 pixel_coord, uint2 dim, int sample_index, sampler_cache cache, int frame, float4 lens) {
	// AA
	float2 xy = float2(pixel_coord);
	xy.x += rnd(pixel_coord, sample_index, 0, cache, frame);
	xy.y += rnd(pixel_coord, sample_index, 1, cache, frame);

	ray r;
	r.min       = 0.0001;
	r.max       = 100.0;
	r.origin    = constant_buffer.eye.xyz;
	r.direction = camera_ray_direction(xy / float2(dim) * 2.0 - 1.0, constant_buffer.eye.xyz);
	if (lens.w > 0.0) {
		float3        focal = r.origin + r.direction * (lens.w / dot(r.direction, lens.xyz));
		tangent_basis b     = create_basis(lens.xyz);
		float         lr    = lens.w * constant_buffer.params1.w * sqrt(rnd(pixel_coord, sample_index, DIM_LENS, cache, frame));
		float         la    = PI2 * rnd(pixel_coord, sample_index, DIM_LENS + 1, cache, frame);
		r.origin            = r.origin + b.tangent * (lr * cos(la)) + b.binormal * (lr * sin(la));
		r.direction         = normalize(focal - r.origin);
	}
	return r;
}
#endif

ray make_ray(float3 origin, float3 direction, float tmin) {
	ray r;
	r.origin    = origin;
	r.direction = direction;
	r.min       = tmin;
	r.max       = 100.0;
	return r;
}

#ifdef _ROULETTE
// Scale for the throughput of a path that goes on, 0 when it ends
float roulette(float3 throughput, float u) {
	float p = clamp(max(max(throughput.r, throughput.g), throughput.b), rr_min, rr_max);
	if (u > p) {
		return 0.0;
	}
	return 1.0 / p;
}
#endif

float3 env_radiance_uv(float2 uv, float env_str) {
	float4 env = sample_lod(mytexture_env, sampler_linear, uv, 0.0);
	return env.rgb * env_str;
}

#ifdef _ENV_SAMPLING
struct env_sample {
	float3 dir;
	float  pdf;
	float2 uv;
};

int clamp_int(int x, int low, int high) {
	if (x < low) {
		return low;
	}
	if (x > high) {
		return high;
	}
	return x;
}

// Direction, pdf, and equirectangular uv
env_sample sample_env(float u1, float u2, float env_angle) {
	float  fi = u1 * float(ENV_CDF_N);
	int    i  = clamp_int(int(fi), 0, ENV_CDF_N - 1);
	float  ju = fi - float(i);
	float4 a  = mytexture_env_cdf[uint2(uint(i & 255), uint(i >> 8))];

	int   cell;
	float jv = 0.0;
	float pdf_uv;
	if (u2 < a.x) {
		cell = i;
		if (a.x > 0.0) {
			jv = u2 / a.x;
		}
		pdf_uv = a.z;
	}
	else {
		cell = clamp_int(int(a.y), 0, ENV_CDF_N - 1);
		if (a.x < 1.0) {
			jv = (u2 - a.x) / (1.0 - a.x);
		}
		pdf_uv = a.w;
	}

	float2 uv      = float2((float(cell & 255) + ju) * INV_CDF_W, (float(cell >> 8) + jv) * INV_CDF_H);
	float  phi     = uv.y * PI;
	float  sin_phi = sin(phi);
	float  pdf     = 0.0;
	if (sin_phi > 0.000001) {
		pdf = pdf_uv / (PI_SQ2 * sin_phi);
	}
	float      ang = uv.x * PI2 - PI - env_angle;
	env_sample res;
	res.dir = float3(sin_phi * cos(ang), -sin_phi * sin(ang), cos(phi));
	res.pdf = pdf;
	res.uv  = uv;
	return res;
}

bool env_sampling() {
	return (int(constant_buffer.params0.w) & 1) != 0;
}

float env_pdf_uv(float2 uv, float dir_z) {
	int    x       = clamp_int(int(frac(uv.x) * float(ENV_CDF_W)), 0, ENV_CDF_W - 1);
	int    y       = clamp_int(int(uv.y * float(ENV_CDF_H)), 0, ENV_CDF_H - 1);
	float4 cdf     = mytexture_env_cdf[uint2(uint(x), uint(y))];
	float  sin_phi = sqrt(max(0.0, 1.0 - dir_z * dir_z));
	if (sin_phi > 0.000001) {
		return cdf.z / (PI_SQ2 * sin_phi);
	}
	return 0.0;
}

uint hash_u32(uint x) {
	x = (x ^ uint(61)) ^ (x >> uint(16));
	x = x * uint(9);
	x = x ^ (x >> uint(4));
	x = x * uint(668265261);
	x = x ^ (x >> uint(15));
	return x;
}

uint pixel_hash(uint2 pixel_coord, int sample_index, int dim) {
	return hash_u32(pixel_coord.x ^ hash_u32(pixel_coord.y ^ hash_u32(uint(sample_index) ^ hash_u32(uint(dim)))));
}

float hash_unorm(uint h) {
	return float(h >> uint(8)) * 0.000000059604644775390625;
}

env_sample sample_env_rng(uint2 pixel_coord, int sample_index, int dim, sampler_cache cache, int frame, float env_angle) {
	uint  h  = pixel_hash(pixel_coord, sample_index, dim);
	float j1 = float((h >> uint(8)) & uint(4095)) * 0.000244140625;
	float j2 = float((h >> uint(20)) & uint(4095)) * 0.000244140625;
	float u1 = rnd(pixel_coord, sample_index, dim, cache, frame) + (j1 - 0.5) * INV_256;
	float u2 = rnd(pixel_coord, sample_index, dim + 1, cache, frame) + (j2 - 0.5) * INV_256;
	return sample_env(u1, u2, env_angle);
}

float mis_weight(float pdf_a, float pdf_b) {
	float a = pdf_a * pdf_a;
	float b = pdf_b * pdf_b;
	return a / max(a + b, 0.000000001);
}

// Cosine weighted bsdf and pdf (reusing precomputed alpha2 and lambda_v)
float4 bsdf_eval(float3 wi, float3 n, float3 wo, float ndotv, float3 diffuse_weight, float3 f0, float alpha2, float lambda_v, float specular_chance) {
	float ndotl = dot(n, wi);
	if (ndotl <= 0.0) {
		return float4(0.0, 0.0, 0.0, 0.0);
	}

	float3 h        = normalize(wo + wi);
	float  ndoth    = max(dot(n, h), 0.0);
	float  vdoth    = max(dot(wo, h), 0.0);
	float  den      = ndoth * ndoth * (alpha2 - 1.0) + 1.0;
	float  d        = alpha2 / max(PI * den * den, 0.000000001);
	float  lambda_l = smith_lambda(ndotl, alpha2);
	float3 fresnel  = f_schlick(f0, vdoth);

	float3 spec = fresnel * (d / ((1.0 + lambda_v + lambda_l) * max(4.0 * ndotv * ndotl, 0.000000001)));
	float3 diff = diffuse_weight * INV_PI;

	float pdf_spec = d / ((1.0 + lambda_v) * max(4.0 * ndotv, 0.000000001));
	float pdf_diff = ndotl * INV_PI;

	return float4((diff + spec) * ndotl, specular_chance * pdf_spec + (1.0 - specular_chance) * pdf_diff);
}

float bsdf_pdf_from_ndoth(float ndoth, float ndotl, float ndotv, float alpha2, float lambda_v, float specular_chance) {
	float den      = ndoth * ndoth * (alpha2 - 1.0) + 1.0;
	float d        = alpha2 / max(PI * den * den, 0.000000001);
	float pdf_spec = d / ((1.0 + lambda_v) * max(4.0 * ndotv, 0.000000001));
	float pdf_diff = ndotl * INV_PI;
	return specular_chance * pdf_spec + (1.0 - specular_chance) * pdf_diff;
}

bool occluded(float3 origin, float3 dir) {
	ray shadow_ray;
	shadow_ray.origin    = origin;
	shadow_ray.direction = dir;
	shadow_ray.min       = 0.0001;
	shadow_ray.max       = 100.0;
	ray_query q;
	ray_query_trace_any(q, scene, shadow_ray);
	return ray_query_hit(q);
}
#endif

#ifdef _GRAINS
const float GRAIN_CELL   = 0.004; // Grain spacing in world units
const float GRAIN_TOP    = 0.002; // Highest grain point above the plane, half a cell
const int   GRAIN_STEPS  = 64;    // Half cells walked before a ray is lost in the packing
// Fast grain
const int GRAIN_BOUNCES = 3; // Grains a path scatters off, the last one only gathers direct light
//
const float GRAIN_BOTTOM = 0.04;  // Rays this far below the plane are lost

struct grain_hit {
	float3 pos;
	float3 nor;
	uint   id;
	int    state; // 0 lost, 1 grain hit, 2 left the packing, above the plane or at the limit
};

uint grain_hash(float3 cell) {
	return hash_u32(uint(int(cell.x)) ^ hash_u32(uint(int(cell.y)) ^ hash_u32(uint(int(cell.z)) ^ uint(1013904223))));
}

// Distance to the grain of a cell along the ray, -1 on miss; normal in xyz
float4 grain_intersect(float3 cell, float3 o, float3 d, float3 p0, float3 pn) {
	// Two hashes sliced into the grain's random values, 10 bits for the center, 8 for the rest
	uint   h      = grain_hash(cell);
	float3 jitter = float3(float(h & uint(1023)), float((h >> uint(10)) & uint(1023)), float((h >> uint(20)) & uint(1023)));
	float3 center = (cell + (jitter + 0.5) / 1024.0) * GRAIN_CELL;
	if (dot(center - p0, pn) > 0.0) {
		return float4(0.0, 0.0, 0.0, -1.0);
	}
	uint  h1     = hash_u32(h);
	float radius = GRAIN_CELL * (0.38 + 0.12 * float(h1 & uint(255)) / 255.0);

	// Bounding sphere first, most candidates miss
	float3 oc = o - center;
	float  bs = dot(oc, d);
	float  cs = dot(oc, oc) - radius * radius;
	if (bs * bs - dot(d, d) * cs < 0.0 || (cs > 0.0 && bs > 0.0)) {
		return float4(0.0, 0.0, 0.0, -1.0);
	}

	// Squashed along a random axis: x + k (x.a) a maps the ellipsoid to a sphere of the radius
	float  az   = float((h1 >> uint(8)) & uint(255)) / 127.5 - 1.0;
	float  aphi = PI2 * float((h1 >> uint(16)) & uint(255)) / 256.0;
	float  ar   = sqrt(max(0.0, 1.0 - az * az));
	float3 axis = float3(ar * cos(aphi), ar * sin(aphi), az);
	float  k    = 1.0 / (0.55 + 0.45 * float(h1 >> uint(24)) / 255.0) - 1.0;

	float3 os   = oc + axis * (k * dot(oc, axis));
	float3 ds   = d + axis * (k * dot(d, axis));
	float  a    = dot(ds, ds);
	float  b    = dot(os, ds);
	float  c    = dot(os, os) - radius * radius;
	float  disc = b * b - a * c;
	if (disc < 0.0) {
		return float4(0.0, 0.0, 0.0, -1.0);
	}
	float t = (-b - sqrt(disc)) / a;
	if (t < 0.0) {
		return float4(0.0, 0.0, 0.0, -1.0);
	}
	float3 ps = os + ds * t;
	float3 nr = normalize(ps + axis * (k * dot(ps, axis)));
	return float4(nr, t);
}

grain_hit trace_grains(float3 o, float3 d, float3 p0, float3 pn, bool any, float t_limit) {
	float  hc   = GRAIN_CELL * 0.5;
	float3 half = floor(o / hc);
	float3 stp  = step(float3(0.0, 0.0, 0.0), d) * 2.0 - 1.0;
	float3 ad     = max(abs(d), float3(0.0000001, 0.0000001, 0.0000001));
	float3 tdelta = float3(hc, hc, hc) / ad;
	float3 bound  = (half + max(stp, float3(0.0, 0.0, 0.0))) * hc;
	float3 tmax   = (bound - o) * stp / ad;
	float  rise   = dot(d, pn);

	grain_hit result;
	result.pos   = o;
	result.nor   = pn;
	result.id    = uint(0);
	result.state = 0;

	// Nearest hit among the candidates, kept while the next half cells share them: every other step on an axis does
	float3 last_lo = float3(0.5, 0.5, 0.5); // No lattice cell
	float  near_t  = 1000000.0;
	float3 near_n  = pn;
	float3 near_c  = float3(0.0, 0.0, 0.0);

	float t_enter = 0.0;
	for (int s = 0; s < GRAIN_STEPS; s += 1) {
		float t_exit = min(min(tmax.x, tmax.y), tmax.z);

		// Cells whose grain can reach into this half cell
		float3 full = floor(half * 0.5);
		float3 lo   = full - float3(1.0, 1.0, 1.0) + (half - full * 2.0);
		if (lo.x != last_lo.x || lo.y != last_lo.y || lo.z != last_lo.z) {
			last_lo = lo;
			near_t  = 1000000.0;
			for (int k = 0; k < 8; k += 1) {
				float3 cell = lo + float3(float(k & 1), float((k >> 1) & 1), float((k >> 2) & 1));
				float4 g    = grain_intersect(cell, o, d, p0, pn);
				if (g.w >= 0.0) {
					if (any && g.w <= t_limit) {
						result.state = 1;
						return result;
					}
					if (g.w >= t_enter - 0.000001 && g.w < near_t) {
						near_t = g.w;
						near_n = g.xyz;
						near_c = cell;
					}
				}
			}
		}
		if (near_t <= min(t_exit, t_limit) + 0.000001) {
			result.pos   = o + d * near_t;
			result.nor   = near_n;
			result.id    = grain_hash(near_c);
			result.state = 1;
			return result;
		}

		if (t_exit >= t_limit) {
			result.pos   = o + d * t_limit;
			result.state = 2;
			return result;
		}

		float3 p = o + d * t_exit;
		float  h = dot(p - p0, pn);
		if (rise > 0.0 && h > GRAIN_TOP) {
			result.pos   = p;
			result.state = 2;
			return result;
		}
		if (h + GRAIN_BOTTOM < 0.0) {
			return result;
		}

		if (tmax.x < tmax.y && tmax.x < tmax.z) {
			half.x += stp.x;
			tmax.x += tdelta.x;
		}
		else if (tmax.y < tmax.z) {
			half.y += stp.y;
			tmax.y += tdelta.y;
		}
		else {
			half.z += stp.z;
			tmax.z += tdelta.z;
		}
		t_enter = t_exit;
	}

	// Skimming along the surface, out in the open
	float3 p = o + d * t_enter;
	if (dot(p - p0, pn) > 0.0) {
		result.pos   = p;
		result.state = 2;
	}
	return result;
}

// Whether the ray crosses the hit triangle from inside, the geometric normal facing the way of the vertex normals
bool leaving_mesh(uint4 a0, uint4 a1, uint4 a2, float2 barycentrics, float3x3 obj_to_world, float3 dir) {
	float2 zw0 = s16_to_f32(a0.y);
	float2 zw1 = s16_to_f32(a1.y);
	float2 zw2 = s16_to_f32(a2.y);
	float3 vp0 = float3(s16_to_f32(a0.x), zw0.x);
	float3 vp1 = float3(s16_to_f32(a1.x), zw1.x);
	float3 vp2 = float3(s16_to_f32(a2.x), zw2.x);
	float3 n   = hit_attribute(float3(s16_to_f32(a0.z), zw0.y), float3(s16_to_f32(a1.z), zw1.y), float3(s16_to_f32(a2.z), zw2.y), barycentrics);
	float3 ng  = cross(vp1 - vp0, vp2 - vp0);
	if (dot(ng, n) < 0.0) {
		ng = -ng;
	}
	return dot(transform_normal(obj_to_world, ng), dir) > 0.0;
}

// Nearest texel the material was drawn to: slivers of the projected uvs can miss every texel center
uint2 drawn_texel(uint g, uint2 texel, uint2 size) {
	if (geometry_texture0(g, texel).a > 0.0) {
		return texel;
	}
	for (int ring = 1; ring < 4; ring += 1) {
		for (int y = -ring; y <= ring; y += 1) {
			for (int x = -ring; x <= ring; x += 1) {
				if (abs(x) == ring || abs(y) == ring) {
					int2  c = int2(int(texel.x) + x, int(texel.y) + y);
					uint2 t = uint2(uint(clamp_int(c.x, 0, int(size.x) - 1)), uint(clamp_int(c.y, 0, int(size.y) - 1)));
					if (geometry_texture0(g, t).a > 0.0) {
						return t;
					}
				}
			}
		}
	}
	return texel;
}

bool grain_geometry(uint g) {
	if (g > uint(21)) {
		return false;
	}
	return ((int(constant_buffer.params0.w) >> (int(g) + 1)) & 1) != 0;
}

// Mineral mix around the material color: mostly quartz and feldspar tones, some white, iron stained and dark grains
float3 grain_color(float3 base, uint id) {
	float  u1 = hash_unorm(hash_u32(id + uint(11)));
	float  u2 = hash_unorm(hash_u32(id + uint(12)));
	float  u3 = hash_unorm(hash_u32(id + uint(13)));
	float3 c  = base * (0.7 + 0.6 * u1);
	c         = lerp(c, float3(luma(c), luma(c), luma(c)), 0.3 * u3);
	if (u2 < 0.06) {
		float l = luma(base) * (0.1 + 0.15 * u3);
		c       = float3(l, l, l * 0.95);
	}
	else if (u2 < 0.16) {
		c = lerp(c, float3(0.92, 0.9, 0.86), 0.6);
	}
	else if (u2 < 0.26) {
		c = c * float3(1.12, 0.8, 0.6);
	}
	return saturate(c);
}
#endif

#ifdef _VOLUMES
const int   VOLUME_MAX          = 4;
const int   VOLUME_STEPS        = 128;  // Most samples per segment
const int   VOLUME_ITERS        = 192;  // Samples and skips of empty blocks per segment
const float VOLUME_BLOCK        = 4.0;  // Cells per side of the blocks marked empty in blue, MESH_VOLUME_BLOCK
const float VOLUME_DENSITY      = 3.0;  // Optical depth scale of the gas at full density
const float FIRE_EMISSION_SCALE = 1000.0;
const float FIRE_LEVEL          = 0.04; // Flame where it starts to glow, full heat 16 times that
const float VOLUME_PHASE        = 0.0795775; // Isotropic scattering, 1 / (4 pi)

bool volume_geometry(uint g) {
	if (g > uint(23)) {
		return false;
	}
	return ((int(constant_buffer.params1.x) >> int(g)) & 1) != 0;
}

// Geometry of a volume, its texture 1 holds the record of the volume, a texel per row:
// grid corner xyz, cell size | cells xyz | transmittance per unit of distance rgb, scattering | box around the gas min xyz,
// flame glow per unit of distance | box max xyz
uint vol_geometry(int v) {
	return (uint(constant_buffer.params1.z) >> uint(v * 5)) & uint(31);
}

float4 vol_record(uint g, int row) {
	return geometry_texture1(g, uint2(uint(row), uint(0)));
}

float3 fire_color(float heat) {
	float k = 1300.0 + 1000.0 * saturate(heat);
	return float3(0.5961, 1.0, 2.3149) * exp(float3(11.3739, 11.3739, 11.3739) - float3(23586.9, 26160.0, 30941.9) / k);
}

float4 volume_cell(uint g, int i, int j, int k, int nx, int ny, int tiles) {
	uint2 t = uint2(uint((k % tiles) * nx + i), uint((k / tiles) * ny + j));
	return geometry_texture0(g, t);
}

struct volume_path {
	float3 emission; // Glow reaching the start of the segment
	float3 trans;    // Transmittance up to the end, or to the scattering
	float  t;        // Where it scatters
	int    state;    // 0 passed, 1 scattered, 2 absorbed
};

volume_path volume_march(float3 o, float3 d, float seg, float tau_target, float jitter, float step_cells, uint seed, bool shadow) {
	volume_path res;
	res.emission = float3(0.0, 0.0, 0.0);
	res.trans    = float3(1.0, 1.0, 1.0);
	res.t        = seg;
	res.state    = 0;

	float3 dd = d;
	if (abs(dd.x) < 0.00000001) {
		dd.x = 0.00000001;
	}
	if (abs(dd.y) < 0.00000001) {
		dd.y = 0.00000001;
	}
	if (abs(dd.z) < 0.00000001) {
		dd.z = 0.00000001;
	}
	float3 inv    = float3(1.0, 1.0, 1.0) / dd;
	float3 toward = step(float3(0.0, 0.0, 0.0), dd); // Far side of a block per axis
	int    count  = int(constant_buffer.params1.y);
	int    passed = 0;
	float  tau    = 0.0;
	for (int n = 0; n < VOLUME_MAX; n += 1) {
		// Nearest volume left
		int   v     = -1;
		float enter = seg;
		float leave = 0.0;
		for (int u = 0; u < VOLUME_MAX; u += 1) {
			if (u < count && ((passed >> u) & 1) == 0) {
				uint   gu  = vol_geometry(u);
				float3 ta  = (vol_record(gu, 3).xyz - o) * inv;
				float3 tb  = (vol_record(gu, 4).xyz - o) * inv;
				float3 tmn = min(ta, tb);
				float3 tmx = max(ta, tb);
				float  en  = max(max(tmn.x, tmn.y), max(tmn.z, 0.0));
				float  le  = min(min(tmx.x, tmx.y), min(tmx.z, seg));
				if (en < le && en < enter) {
					v     = u;
					enter = en;
					leave = le;
				}
			}
		}
		if (v < 0) {
			return res;
		}
		passed           = passed + (1 << v);
		uint   g         = vol_geometry(v);
		float4 grid      = vol_record(g, 0);
		float4 cells     = vol_record(g, 1);
		float4 smoke     = vol_record(g, 2);
		float  glow_unit = vol_record(g, 3).w;
		int    nx        = int(cells.x);
		int    ny        = int(cells.y);
		int    nz        = int(cells.z);
		int    tiles     = int(geometry_texture0_size(g).x) / nx;
		float3 absorb    = log(max(smoke.xyz, float3(0.001, 0.001, 0.001))) * VOLUME_DENSITY; // Per unit of density and distance
		float  scatter   = smoke.w * VOLUME_DENSITY;
		if (shadow) {
			absorb = absorb - scatter;
		}
		float3 dq = d / grid.w; // Cells per unit of distance

		// Cells apart, fewer for long segments, the jitter evens the steps out over the samples
		float dt = grid.w * step_cells;
		if (leave - enter > dt * float(VOLUME_STEPS)) {
			dt = (leave - enter) / float(VOLUME_STEPS);
		}
		float tb = enter; // Start of the interval the next sample stands for
		for (int s = 0; s < VOLUME_ITERS && tb < leave; s += 1) {
			float  t  = tb + jitter * dt;
			float3 q  = (o - grid.xyz) / grid.w + dq * t;
			uint   h  = hash_u32(seed ^ uint(s * 7919 + v * 104729));
			float3 qs = q + float3(float(h & uint(1023)), float((h >> uint(10)) & uint(1023)), float((h >> uint(20)) & uint(1023))) / 1024.0 - 0.5;
			float3 fl = floor(qs);
			int    i  = clamp_int(int(fl.x), 0, nx - 1);
			int    j  = clamp_int(int(fl.y), 0, ny - 1);
			int    k  = clamp_int(int(fl.z), 0, nz - 1);
			float4 c  = volume_cell(g, i, j, k, nx, ny, tiles);
			if (c.b > 0.5) {
				// Empty block, gas free a cell around it too, on to where the ray leaves it
				float3 lo = floor(float3(float(i), float(j), float(k)) / VOLUME_BLOCK) * VOLUME_BLOCK;
				float3 ex = (lo + toward * VOLUME_BLOCK - q) * grid.w * inv;
				tb        = t + max(min(min(ex.x, ex.y), ex.z), 0.0) + grid.w * 0.01;
			}
			else {
				float3 glow = float3(0.0, 0.0, 0.0);
				if (c.r > FIRE_LEVEL && !shadow) {
					float heat = saturate(log(c.r / FIRE_LEVEL) / 2.7725887); // log(16)
					glow       = fire_color(heat) * (glow_unit * heat);
				}
				// Thin smoke changes little, twice as far
				float h = dt;
				if (c.r <= FIRE_LEVEL && c.g < 0.05) {
					h = dt * 2.0;
				}
				// Glow of the step, dimmed by the gas before it
				res.emission += res.trans * glow * h;
				if (!shadow) {
					tau += scatter * c.g * h;
				}
				if (tau >= tau_target) {
					res.t     = t;
					res.state = 1;
					return res;
				}
				res.trans = res.trans * exp(absorb * (c.g * h));
				if (max(max(res.trans.x, res.trans.y), res.trans.z) < 0.002) {
					res.state = 2;
					return res;
				}
				tb += h;
			}
		}
	}
	return res;
}
#endif

#ifdef _FOG
const float FOG_DENSITY_SCALE  = 0.5;
const float FOG_HEIGHT_FALLOFF = 0.25;
const float FOG_BASE_Z         = 0.0;
const float FOG_MAX_DIST       = 25.0;
const float FOG_ANISOTROPY     = 0.5;

float fog_tau_above(float oz, float dz, float a, float b, float sigma0) {
	float len = b - a;
	if (len <= 0.0) {
		return 0.0;
	}
	float za = oz + a * dz;
	float zb = oz + b * dz;
	float sa = sigma0 * exp(-FOG_HEIGHT_FALLOFF * max(za - FOG_BASE_Z, 0.0));
	float c  = FOG_HEIGHT_FALLOFF * dz;
	if (abs(c) < 0.0001) {
		return sa * len;
	}
	float sb = sigma0 * exp(-FOG_HEIGHT_FALLOFF * max(zb - FOG_BASE_Z, 0.0));
	return max((sa - sb) / c, 0.0);
}

float fog_sample_above(float oz, float dz, float a, float b, float sigma0, float tau_target) {
	float za = oz + a * dz;
	float sa = sigma0 * exp(-FOG_HEIGHT_FALLOFF * max(za - FOG_BASE_Z, 0.0));
	float c  = FOG_HEIGHT_FALLOFF * dz;
	if (abs(c) < 0.0001) {
		return min(a + tau_target / max(sa, 0.0000001), b);
	}
	float st = max(sa - c * tau_target, 0.0000001);
	return clamp(a - log(st / max(sa, 0.0000001)) / c, a, b);
}

float fog_optical_depth(float3 o, float3 d, float seg) {
	float sigma0 = constant_buffer.params2.w * FOG_DENSITY_SCALE;
	float len    = min(seg, FOG_MAX_DIST);
	if (sigma0 <= 0.0 || len <= 0.0) {
		return 0.0;
	}
	float oz = o.z;
	float dz = d.z;
	float z1 = oz + len * dz;
	if (oz <= FOG_BASE_Z && z1 <= FOG_BASE_Z) {
		return sigma0 * len;
	}
	if (oz >= FOG_BASE_Z && z1 >= FOG_BASE_Z) {
		return fog_tau_above(oz, dz, 0.0, len, sigma0);
	}
	float t_plane = clamp((FOG_BASE_Z - oz) / dz, 0.0, len);
	if (oz < FOG_BASE_Z) {
		return sigma0 * t_plane + fog_tau_above(oz, dz, t_plane, len, sigma0);
	}
	return fog_tau_above(oz, dz, 0.0, t_plane, sigma0) + sigma0 * (len - t_plane);
}

float fog_sample_distance(float3 o, float3 d, float seg, float tau_target) {
	float sigma0 = constant_buffer.params2.w * FOG_DENSITY_SCALE;
	float len    = min(seg, FOG_MAX_DIST);
	if (sigma0 <= 0.0 || len <= 0.0) {
		return -1.0;
	}
	float oz = o.z;
	float dz = d.z;
	float z1 = oz + len * dz;
	if (oz <= FOG_BASE_Z && z1 <= FOG_BASE_Z) {
		float t = tau_target / sigma0;
		if (t < len) {
			return t;
		}
		return -1.0;
	}
	if (oz >= FOG_BASE_Z && z1 >= FOG_BASE_Z) {
		if (tau_target < fog_tau_above(oz, dz, 0.0, len, sigma0)) {
			return fog_sample_above(oz, dz, 0.0, len, sigma0, tau_target);
		}
		return -1.0;
	}
	float t_plane = clamp((FOG_BASE_Z - oz) / dz, 0.0, len);
	if (oz < FOG_BASE_Z) {
		float tau0 = sigma0 * t_plane;
		if (tau_target < tau0) {
			return tau_target / sigma0;
		}
		float rem = tau_target - tau0;
		if (rem < fog_tau_above(oz, dz, t_plane, len, sigma0)) {
			return fog_sample_above(oz, dz, t_plane, len, sigma0, rem);
		}
		return -1.0;
	}
	float tau0 = fog_tau_above(oz, dz, 0.0, t_plane, sigma0);
	if (tau_target < tau0) {
		return fog_sample_above(oz, dz, 0.0, t_plane, sigma0, tau_target);
	}
	float rem = tau_target - tau0;
	if (rem < sigma0 * (len - t_plane)) {
		return t_plane + rem / sigma0;
	}
	return -1.0;
}

float hg_phase(float cos_theta, float g) {
	float g2    = g * g;
	float denom = max(1.0 + g2 - 2.0 * g * cos_theta, 0.0001);
	return (1.0 - g2) / (4.0 * PI * denom * sqrt(denom));
}

float3 sample_hg(float3 dir, float g, float u1, float u2) {
	float cos_theta;
	if (abs(g) < 0.001) {
		cos_theta = 1.0 - 2.0 * u1;
	}
	else {
		float s   = (1.0 - g * g) / (1.0 - g + 2.0 * g * u1);
		cos_theta = clamp((1.0 + g * g - s * s) / (2.0 * g), -1.0, 1.0);
	}
	float         sin_theta = sqrt(max(0.0, 1.0 - cos_theta * cos_theta));
	float         phi       = PI2 * u2;
	tangent_basis b         = create_basis(dir);
	return normalize(b.tangent * (sin_theta * cos(phi)) + b.binormal * (sin_theta * sin(phi)) + dir * cos_theta);
}
#endif

#ifdef _ENV_SAMPLING
// Transmittance of gas and fog along an unoccluded shadow ray
float3 gas_transmittance(float3 origin, float3 dir, uint2 px, int sample_index, int seed_dim, bool has_volumes, bool has_fog) {
	float3 tr = float3(1.0, 1.0, 1.0);
#ifdef _VOLUMES
	if (has_volumes) {
		uint        seed   = pixel_hash(px, sample_index, seed_dim);
		float       jitter = hash_unorm(hash_u32(seed ^ uint(1640531527)));
		volume_path vp     = volume_march(origin, dir, 100.0, 1000000.0, jitter, 4.0, seed, true);
		tr                 = vp.trans;
	}
#endif
#ifdef _FOG
	if (has_fog) {
		tr = tr * exp(-fog_optical_depth(origin, dir, FOG_MAX_DIST));
	}
#endif
	return tr;
}
#endif

struct surface_frame {
	float3 hit;
	float3 n;
	float3 ng;
	float3 wo;
	float  ndotv;
	float3 tangent;
	float3 binormal;
	float3 diffuse_weight;
	float3 f0;
	float  specular_chance;
	float  alpha;
	float  alpha2;
	float  lambda_v;
	float3 emission;
#ifdef _TRANSLUCENCY
	float3 weight;
#endif
	int    kind; // 0 = miss, 1 = opaque, 2 = emission, 3 = fallback (special material)
};

surface_frame eval_primary_hit(float3 ro, float3 rd, float uv_scale, float env_str, float env_angle, bool hide_env) {
	surface_frame sf;
	sf.hit             = float3(0.0, 0.0, 0.0);
	sf.n               = float3(0.0, 0.0, 1.0);
	sf.ng              = float3(0.0, 0.0, 1.0);
	sf.wo              = -rd;
	sf.ndotv           = 1.0;
	sf.tangent         = float3(1.0, 0.0, 0.0);
	sf.binormal        = float3(0.0, 1.0, 0.0);
	sf.diffuse_weight  = float3(0.0, 0.0, 0.0);
	sf.f0              = float3(0.04, 0.04, 0.04);
	sf.specular_chance = 0.5;
	sf.alpha           = 0.25;
	sf.alpha2          = 0.0625;
	sf.lambda_v        = 0.0;
	sf.emission        = float3(0.0, 0.0, 0.0);
#ifdef _TRANSLUCENCY
	sf.weight          = float3(1.0, 1.0, 1.0);
#endif
	sf.kind            = 0;

	ray_query q;
	ray_query_trace(q, scene, make_ray(ro, rd, 0.0001));
	if (!ray_query_hit(q)) {
		if (hide_env) {
			sf.emission = float3(0.0275, 0.0275, 0.0275);
		}
		else {
			sf.emission = env_radiance_uv(equirect(rd, env_angle), env_str);
		}
		return sf;
	}

	uint   g            = ray_query_geometry(q);
	float2 barycentrics = ray_query_barycentrics(q);
	uint4  a0           = ray_query_vertex(q, 0); // posxy, poszw, nor, tex
	uint4  a1           = ray_query_vertex(q, 1);
	uint4  a2           = ray_query_vertex(q, 2);

	float2 uv0    = s16_to_f32(a0.w);
	float2 uv1    = s16_to_f32(a1.w);
	float2 uv2    = s16_to_f32(a2.w);
	float2 ftc    = frac(hit_attribute2d(uv0, uv1, uv2, barycentrics) * uv_scale);
	uint2  size0  = geometry_texture0_size(g);
	uint2  size1  = geometry_texture1_size(g);
	uint2  size2  = geometry_texture2_size(g);
	uint2  texel0 = uint2(ftc * float2(size0));
	uint2  texel1 = uint2(ftc * float2(size1));
	uint2  texel2 = uint2(ftc * float2(size2));

	// Issue texture fetches back-to-back to overlap memory latency with vertex/normal math
	float4 tex0 = geometry_texture0(g, texel0);
	float4 tex1 = geometry_texture1(g, texel1);
	float4 tex2 = geometry_texture2(g, texel2);

	float ray_t = ray_query_distance(q);
	sf.hit      = ro + rd * ray_t;

	float2 zw0 = s16_to_f32(a0.y);
	float2 zw1 = s16_to_f32(a1.y);
	float2 zw2 = s16_to_f32(a2.y);
	float3 vp0 = float3(s16_to_f32(a0.x), zw0.x);
	float3 vp1 = float3(s16_to_f32(a1.x), zw1.x);
	float3 vp2 = float3(s16_to_f32(a2.x), zw2.x);
	float3 vn0 = float3(s16_to_f32(a0.z), zw0.y);
	float3 vn1 = float3(s16_to_f32(a1.z), zw1.y);
	float3 vn2 = float3(s16_to_f32(a2.z), zw2.y);

	float3 n_object = hit_attribute(vn0, vn1, vn2, barycentrics);
	float3 e1       = vp1 - vp0;
	float3 e2       = vp2 - vp0;
	float3 ng       = cross(e1, e2);
	if (dot(ng, ng) <= 0.00000000000000000001) {
		ng = n_object;
	}
	if (dot(ng, n_object) < 0.0) {
		ng = -ng;
	}

	float3x3 obj_to_world = ray_query_object_to_world(q);
	float3   n            = transform_normal(obj_to_world, n_object);
	ng                    = transform_normal(obj_to_world, ng);
	bool     back_face    = dot(ng, rd) > 0.0;
	if (back_face) {
		ng = -ng;
		n  = -n;
	}

	float3 texcolor = srgb_to_linear(tex0.rgb);

#ifdef _SUBSURFACE
	int  matid          = int(tex1.a * 255.0 + 0.5) % 3;
	bool medium_surface = matid == 2;
#else
#ifdef _EMISSION
	int  matid          = int(tex1.a * 255.0 + 0.5) % 3;
#endif
	bool medium_surface = false;
#endif

#ifdef _TRANSLUCENCY
	if (!medium_surface && !ray_query_front_face(q)) {
		sf.weight = pow(max(texcolor, 0.001), ray_t * tex0.a);
	}
#endif

#ifdef _EMISSION
	if (matid == 1) {
#ifdef _TRANSLUCENCY
		sf.emission = sf.weight * texcolor * 100.0;
#else
		sf.emission = texcolor * 100.0;
#endif
		sf.kind     = 2;
		return sf;
	}
#endif

#ifdef _SUBSURFACE
	if (medium_surface) {
		sf.kind = 3;
		return sf;
	}
#endif

#ifdef _TRANSLUCENCY
	if (tex0.a < 1.0) {
		sf.kind = 3;
		return sf;
	}
#endif

	if (size1.x > uint(1) || abs(tex1.r - 0.5) > 0.01 || abs(tex1.g - 0.5) > 0.01) {
		tangent_basis uv_basis = create_uv_basis_edges(obj_to_world * e1, obj_to_world * e2, uv0, uv1, uv2, n);
		float3        uv_t     = uv_basis.tangent;
		float3        uv_b     = uv_basis.binormal;
		if (back_face) {
			uv_b = -uv_b;
		}
		float3 tn = normalize(tex1.rgb * 2.0 - 1.0);
		n         = normalize(uv_t * tn.x - uv_b * tn.y + n * tn.z);
		if (dot(n, ng) < 0.0001) {
			n = normalize(n + ng * (0.0001 - dot(n, ng)));
		}
	}

	float3 wo    = -rd;
	float  ndotv = dot(n, wo);
	if (ndotv < 0.001) {
		n           = normalize(n + wo * (0.001 - ndotv));
		float ndotg = dot(n, ng);
		if (ndotg < 0.001) {
			n = normalize(n + ng * (0.001 - ndotg));
		}
		ndotv = max(dot(n, wo), 0.001);
	}

	tangent_basis nbasis = create_basis(n);
	float3        albedo = surface_albedo(texcolor, tex2.b);
	float3        f0     = surface_specular(texcolor, tex2.b);
	float         rough  = tex2.g;
	float3        spec_w = spec_directional_albedo(f0, ndotv, rough);
	float3        diff_w = albedo * (1.0 - spec_w);
	float         ls     = luma(spec_w);
	float         ld     = luma(diff_w);
	float         sc     = clamp(ls / max(ls + ld, 0.00001), 0.05, 0.995);
	float         alpha  = max(rough * rough, 0.001);
	float         alpha2 = alpha * alpha;

	sf.n               = n;
	sf.ng              = ng;
	sf.wo              = wo;
	sf.ndotv           = ndotv;
	sf.tangent         = nbasis.tangent;
	sf.binormal        = nbasis.binormal;
	sf.diffuse_weight  = diff_w;
	sf.f0              = f0;
	sf.specular_chance = sc;
	sf.alpha           = alpha;
	sf.alpha2          = alpha2;
	sf.lambda_v        = smith_lambda(ndotv, alpha2);
	sf.kind            = 1;
	return sf;
}

float3 trace_path(uint2 px, int sample_index, sampler_cache cache, int frame, float3 ro, float3 rd, float3 throughput, float bsdf_pdf, int start_i, int init_scatters,
                  float env_str, float env_angle, float uv_scale, bool hide_env, bool use_env, bool has_volumes, bool has_fog, bool has_matid) {
	float3 accum = float3(0.0, 0.0, 0.0);
	float  rmin  = 0.0001;
#ifdef _ROULETTE
	int scatters = init_scatters;
#endif
#ifdef _SUBSURFACE
	int    medium_depth = 0;
	float  medium_sigma = 0.0;
	float3 medium_color = float3(1.0, 1.0, 1.0);
#endif
#ifdef _GRAINS
	bool   in_grains     = false;
	float3 grain_p0      = float3(0.0, 0.0, 0.0);
	float3 grain_n       = float3(0.0, 0.0, 1.0);
	float3 grain_base    = float3(0.0, 0.0, 0.0);
	float  grain_rough   = 0.0;
	float  grain_metal   = 0.0;
	int    grain_bounces = 0;
#endif
	int lead = 0; // Iterations the camera ray spent crossing into the grains, before it met anything

	for (int i = start_i; i < DEPTH; i += 1) {
		int dim_base = DIM_BOUNCE + i * DIM_PER_BOUNCE;

		// Shading point, from a surface or a grain
		float3   hit        = float3(0.0, 0.0, 0.0);
		float3   n          = float3(0.0, 0.0, 1.0);
		float3   ng         = float3(0.0, 0.0, 1.0);
		float3   texcolor   = float3(0.0, 0.0, 0.0);
		float4   tex0       = float4(0.0, 0.0, 0.0, 1.0);
		float4   tex1       = float4(0.0, 0.0, 0.0, 0.0);
		float4   tex2       = float4(0.0, 0.0, 0.0, 0.0);
		bool     back_face  = false;
		bool     normal_map = false;
		uint2    size1      = uint2(uint(1), uint(1));
		float3   e1         = float3(1.0, 0.0, 0.0);
		float3   e2         = float3(0.0, 1.0, 0.0);
		float2   uv0        = float2(0.0, 0.0);
		float2   uv1        = float2(0.0, 0.0);
		float2   uv2        = float2(0.0, 0.0);
		float3   n_object   = float3(0.0, 0.0, 1.0);
		float3x3 obj_to_world;
		bool     grain_shade = false;

		ray_query q;
		ray_query_trace(q, scene, make_ray(ro, rd, rmin));
		rmin           = 0.0001;
		bool scene_hit = ray_query_hit(q);

#ifdef _FOG
		float fog_t = -1.0;
		if (has_fog && !in_grains && medium_depth == 0) {
			float fseg = 100.0;
			if (scene_hit) {
				fseg = ray_query_distance(q);
			}
			float fog_tau = 0.0 - log(max(1.0 - rnd(px, sample_index, dim_base + DIM_MEDIUM, cache, frame), 0.0000001));
			fog_t         = fog_sample_distance(ro, rd, fseg, fog_tau);
		}
#endif

#ifdef _VOLUMES
		// Through the smoke and flame on the way to the hit
		if (has_volumes && !in_grains) {
			float seg = 100.0;
			if (scene_hit) {
				seg = ray_query_distance(q);
			}
#ifdef _FOG
			if (fog_t >= 0.0) {
				seg = min(seg, fog_t);
			}
#endif
			float u_vol = rnd(px, sample_index, dim_base + DIM_MEDIUM, cache, frame);
#ifdef _FOG
			if (has_fog) {
				u_vol = hash_unorm(pixel_hash(px, sample_index, dim_base + 2713));
			}
#endif
			float tau_target = 0.0 - log(max(1.0 - u_vol, 0.0000001));
			float jitter     = hash_unorm(pixel_hash(px, sample_index, dim_base + 977));
			float step_cells = 4.0; // Coarser after a bounce
			if (i == lead) {
				step_cells = 2.0;
			}
			uint        seed = pixel_hash(px, sample_index, dim_base + 1931);
			volume_path vp   = volume_march(ro, rd, seg, tau_target, jitter, step_cells, seed, false);
			accum += throughput * vp.emission;
			if (vp.state == 2) {
				break;
			}
			throughput *= vp.trans;
			if (vp.state == 1) {
#ifdef _ROULETTE
				if (scatters >= rr_start) {
					float rr = roulette(throughput, rnd(px, sample_index, dim_base + DIM_RR, cache, frame));
					if (rr == 0.0) {
						break;
					}
					throughput *= rr;
				}
				scatters += 1;
#endif
				ro = ro + rd * vp.t;
#ifdef _ENV_SAMPLING
				// Light of the environment scattered toward the ray, through the gas around
				if (use_env) {
					env_sample light = sample_env_rng(px, sample_index, dim_base + DIM_LIGHT, cache, frame, env_angle);
					if (light.pdf > 0.0 && !occluded(ro, light.dir)) {
						float3 tr = gas_transmittance(ro, light.dir, px, sample_index, dim_base + 3747, has_volumes, has_fog);
						accum += clamp(throughput * tr * env_radiance_uv(light.uv, env_str) * (VOLUME_PHASE * mis_weight(light.pdf, VOLUME_PHASE) / light.pdf), 0.0, 8.0);
					}
				}
#endif
				// Scattered evenly in all directions, the dimensions of a surface bounce are free here
				rd = uniform_sphere(rnd(px, sample_index, dim_base + DIM_DIR, cache, frame),
				                    rnd(px, sample_index, dim_base + DIM_DIR + 1, cache, frame));
#ifdef _ENV_SAMPLING
				bsdf_pdf = VOLUME_PHASE;
#endif
				continue;
			}
		}
#endif

#ifdef _FOG
		if (fog_t >= 0.0) {
			throughput *= min(constant_buffer.params2.rgb, float3(0.95, 0.95, 0.95));
#ifdef _ROULETTE
			if (scatters >= rr_start) {
				float rr = roulette(throughput, rnd(px, sample_index, dim_base + DIM_RR, cache, frame));
				if (rr == 0.0) {
					break;
				}
				throughput *= rr;
			}
			scatters += 1;
#endif
			ro = ro + rd * fog_t;
#ifdef _ENV_SAMPLING
			if (use_env) {
				env_sample light = sample_env_rng(px, sample_index, dim_base + DIM_LIGHT, cache, frame, env_angle);
				if (light.pdf > 0.0 && !occluded(ro, light.dir)) {
					float  phase = hg_phase(dot(rd, light.dir), FOG_ANISOTROPY);
					float3 tr    = gas_transmittance(ro, light.dir, px, sample_index, dim_base + 4219, has_volumes, has_fog);
					accum += clamp(throughput * tr * env_radiance_uv(light.uv, env_str) * (phase * mis_weight(light.pdf, phase) / light.pdf), 0.0, 8.0);
				}
			}
#endif
			float3 prev_dir = rd;
			rd              = sample_hg(prev_dir, FOG_ANISOTROPY, rnd(px, sample_index, dim_base + DIM_DIR, cache, frame),
			                            rnd(px, sample_index, dim_base + DIM_DIR + 1, cache, frame));
#ifdef _ENV_SAMPLING
			bsdf_pdf = hg_phase(dot(prev_dir, rd), FOG_ANISOTROPY);
#endif
			continue;
		}
#endif

#ifdef _GRAINS
		grain_hit gh;
		gh.pos   = ro;
		gh.nor   = float3(0.0, 0.0, 1.0);
		gh.id    = uint(0);
		gh.state = 0;
		if (in_grains) {
			float t_limit = 100.0;
			if (scene_hit) {
				t_limit = ray_query_distance(q);
			}
			gh = trace_grains(ro, rd, grain_p0, grain_n, false, t_limit);
			if (gh.state == 0) {
				break;
			}
			if (gh.state == 1) {
				grain_shade = true;
			}
			else {
				in_grains = false; // On to whatever the ray meets
			}
		}
#endif

		if (!grain_shade) {
			if (!scene_hit) {
#ifdef _SUBSURFACE
				if (medium_depth > 0) {
					// Open-body volumetric scattering (e.g., deep ocean plane with no seabed below)
					float sigma = medium_sigma * float(medium_depth);
					if (sigma <= 0.0001) {
						break;
					}
					float ts = -log(max(1.0 - rnd(px, sample_index, dim_base + DIM_MEDIUM, cache, frame), 0.0000001)) / sigma;
					throughput *= pow(max(medium_color, float3(0.001, 0.001, 0.001)), ts);
#ifdef _ROULETTE
					if (scatters >= rr_start) {
						float rr = roulette(throughput, rnd(px, sample_index, dim_base + DIM_RR, cache, frame));
						if (rr == 0.0) {
							break;
						}
						throughput *= rr;
					}
					scatters += 1;
#endif
					ro       = ro + rd * ts;
					rd       = uniform_sphere(rnd(px, sample_index, dim_base + DIM_MEDIUM + 1, cache, frame),
					                          rnd(px, sample_index, dim_base + DIM_MEDIUM + 2, cache, frame));
					bsdf_pdf = -1.0;
					continue;
				}
#endif
				float3 texenv;
				float  weight = 1.0;
				if (i == lead && hide_env) {
					texenv = float3(0.0275, 0.0275, 0.0275);
				}
				else {
					float2 env_uv = equirect(rd, env_angle);
					texenv        = env_radiance_uv(env_uv, env_str);
#ifdef _ENV_SAMPLING
					if (bsdf_pdf > 0.0 && use_env) {
						weight = mis_weight(bsdf_pdf, env_pdf_uv(env_uv, rd.z));
					}
#endif
				}
				accum += clamp(throughput * texenv * weight, 0.0, 8.0);
				break;
			}

			float ray_t = ray_query_distance(q);

#ifdef _SUBSURFACE
			if (medium_depth > 0) {
				// Free flight through the medium, scatter before the surface or absorb along the way
				float sigma = medium_sigma * float(medium_depth);
				float ts    = ray_t + 1.0;
				if (sigma > 0.0) {
					ts = -log(max(1.0 - rnd(px, sample_index, dim_base + DIM_MEDIUM, cache, frame), 0.0000001)) / sigma;
				}
				if (ts < ray_t) {
					throughput *= pow(max(medium_color, float3(0.001, 0.001, 0.001)), ts);
#ifdef _ROULETTE
					if (scatters >= rr_start) {
						float rr = roulette(throughput, rnd(px, sample_index, dim_base + DIM_RR, cache, frame));
						if (rr == 0.0) {
							break;
						}
						throughput *= rr;
					}
					scatters += 1;
#endif
					ro       = ro + rd * ts;
					rd       = uniform_sphere(rnd(px, sample_index, dim_base + DIM_MEDIUM + 1, cache, frame),
					                          rnd(px, sample_index, dim_base + DIM_MEDIUM + 2, cache, frame));
					bsdf_pdf = -1.0; // Not covered by light sampling
					continue;
				}
				throughput *= pow(max(medium_color, float3(0.001, 0.001, 0.001)), ray_t);
			}
#endif

			uint   g            = ray_query_geometry(q);
			float2 barycentrics = ray_query_barycentrics(q);
			uint4  a0           = ray_query_vertex(q, 0); // posxy, poszw, nor, tex
			uint4  a1           = ray_query_vertex(q, 1);
			uint4  a2           = ray_query_vertex(q, 2);

			uv0        = s16_to_f32(a0.w);
			uv1        = s16_to_f32(a1.w);
			uv2        = s16_to_f32(a2.w);
			float2 vuv = hit_attribute2d(uv0, uv1, uv2, barycentrics);

#ifdef _VOLUMES
			if (volume_geometry(g)) {
				// Spark, the only triangles of the gas the path tracer gets
				accum += throughput * fire_color(vuv.x) * ((0.0 - max(vuv.y, -1.0)) * FIRE_EMISSION_SCALE);
				break;
			}
#endif

			float2 ftc    = frac(vuv * uv_scale);
			uint2  size0  = geometry_texture0_size(g);
			uint2  size2  = geometry_texture2_size(g);
			uint2  texel0 = uint2(ftc * float2(size0));
			uint2  texel2 = uint2(ftc * float2(size2));

#ifdef _INDIRECT_SKIP_NORMAL
			bool fetch_tex1 = false;
			normal_map      = false;
#else
			bool fetch_tex1 = (i == 0) || has_matid;
			normal_map      = i == 0;
#endif

			bool is_grain = false;
#ifdef _GRAINS
			is_grain = grain_geometry(g);
#endif
			// Issue texture fetches back-to-back to overlap memory latency with vertex/normal math
			if (!is_grain) {
				tex0 = geometry_texture0(g, texel0);
				if (fetch_tex1) {
					size1 = geometry_texture1_size(g);
					tex1  = geometry_texture1(g, uint2(ftc * float2(size1)));
				}
				tex2 = geometry_texture2(g, texel2);
			}

			hit = ro + rd * ray_t;

			float2 zw0 = s16_to_f32(a0.y);
			float2 zw1 = s16_to_f32(a1.y);
			float2 zw2 = s16_to_f32(a2.y);
			float3 vp0 = float3(s16_to_f32(a0.x), zw0.x);
			float3 vp1 = float3(s16_to_f32(a1.x), zw1.x);
			float3 vp2 = float3(s16_to_f32(a2.x), zw2.x);
			float3 vn0 = float3(s16_to_f32(a0.z), zw0.y);
			float3 vn1 = float3(s16_to_f32(a1.z), zw1.y);
			float3 vn2 = float3(s16_to_f32(a2.z), zw2.y);

			n_object = hit_attribute(vn0, vn1, vn2, barycentrics);
			if (normal_map && (size1.x > uint(1) || abs(tex1.r - 0.5) > 0.01 || abs(tex1.g - 0.5) > 0.01)) {
				n_object = normalize(n_object);
			}

			e1 = vp1 - vp0;
			e2 = vp2 - vp0;
			ng = cross(e1, e2);
			if (dot(ng, ng) <= 0.00000000000000000001) {
				ng = n_object;
			}
			if (dot(ng, n_object) < 0.0) {
				ng = -ng;
			}

			obj_to_world = ray_query_object_to_world(q);
			n            = transform_normal(obj_to_world, n_object);
			ng           = transform_normal(obj_to_world, ng);

			back_face = dot(ng, rd) > 0.0;
			if (back_face) {
				ng = -ng;
				n  = -n;
			}

#ifdef _GRAINS
			if (is_grain) {
				if (lead == i) {
					lead += 1;
				}
				if (back_face) {
					// Leaving the sand, not a surface
					ro = offset_ray(hit, ng, rd);
					continue;
				}
				uint2  gtexel  = drawn_texel(g, texel0, size0);
				uint2  gtexel2 = gtexel;
				if (size2.x <= uint(1)) {
					gtexel2 = uint2(uint(0), uint(0));
				}
				float4 gtex0  = geometry_texture0(g, gtexel);
				float4 gtex2  = geometry_texture2(g, gtexel2);
				// The smooth normal bounds the grains, facets of the quantized mesh can be far off.
				// Where the ray would not run into the grains below it, the facet it hit does
				in_grains   = true;
				grain_p0    = hit;
				grain_n     = n;
				if (dot(rd, n) > -0.05) {
					grain_n = ng;
				}
				grain_base  = srgb_to_linear(gtex0.rgb);
				grain_rough = gtex2.g;
				grain_metal = gtex2.b;
				// Back up to where the ray crossed the top of the grains, the way there is clear,
				// and trace again past this hit for where the ray leaves the mesh
				float back = min(GRAIN_TOP / max(-dot(rd, grain_n), 0.05), ray_t * 0.999);
				ro         = hit - rd * back;
				rmin       = back + 0.0001;
				continue;
			}
#endif

			texcolor = srgb_to_linear(tex0.rgb);

#ifdef _SUBSURFACE
			int  matid          = int(tex1.a * 255.0 + 0.5) % 3;
			bool medium_surface = matid == 2;
#else
			bool medium_surface = false;
#endif

#ifdef _TRANSLUCENCY
			if (!medium_surface && !ray_query_front_face(q)) {
				throughput *= pow(max(texcolor, 0.001), ray_t * tex0.a);
			}
#endif

#ifdef _EMISSION
#ifdef _SUBSURFACE
			if (matid == 1) {
#else
			if (int(tex1.a * 255.0 + 0.5) % 3 == 1) { // matid
#endif
				accum += throughput * texcolor * 100.0;
				break;
			}
#endif

#ifdef _SUBSURFACE
			if (medium_surface) {
				// Apply high-res normal map (e.g., FFT ocean capillary ripples) before dielectric reflection/refraction.
				// Bilinearly filter tex1.rgb when > 1x1 so glossy water reflections have no nearest-neighbor contour steps.
				if (fetch_tex1 && (size1.x > uint(1) || abs(tex1.r - 0.5) > 0.01 || abs(tex1.g - 0.5) > 0.01)) {
					float3 n_rgb = tex1.rgb;
					if (size1.x > uint(1) && size1.y > uint(1)) {
						float2 fp  = ftc * float2(size1) - float2(0.5, 0.5);
						int2   i0  = int2(floor(fp));
						float2 ff  = frac(fp);
						uint2  mx  = size1 - uint2(uint(1), uint(1));
						uint2  c00 = uint2(uint(clamp(i0.x, 0, int(mx.x))), uint(clamp(i0.y, 0, int(mx.y))));
						uint2  c10 = uint2(uint(clamp(i0.x + 1, 0, int(mx.x))), c00.y);
						uint2  c01 = uint2(c00.x, uint(clamp(i0.y + 1, 0, int(mx.y))));
						uint2  c11 = uint2(c10.x, c01.y);
						float3 n00 = geometry_texture1(g, c00).rgb;
						float3 n10 = geometry_texture1(g, c10).rgb;
						float3 n01 = geometry_texture1(g, c01).rgb;
						float3 n11 = geometry_texture1(g, c11).rgb;
						n_rgb      = lerp(lerp(n00, n10, ff.x), lerp(n01, n11, ff.x), ff.y);
					}
					tangent_basis uv_basis = create_uv_basis_edges(obj_to_world * e1, obj_to_world * e2, uv0, uv1, uv2, n);
					float3        uv_t     = uv_basis.tangent;
					float3        uv_b     = uv_basis.binormal;
					if (back_face) {
						uv_b = -uv_b;
					}
					float3 tn = normalize(n_rgb * 2.0 - 1.0);
					n         = normalize(uv_t * tn.x - uv_b * tn.y + n * tn.z);
					if (dot(n, ng) < 0.0001) {
						n = normalize(n + ng * (0.0001 - dot(n, ng)));
					}
				}
				// Smooth to rough dielectric with ior = 1 + metallic
				// Inside, 1 - occlusion sets the scattering density and base color the transmittance per unit of distance
				float  ior      = 1.0 + tex2.b;
				bool   entering = !back_face;
				bool   crosses  = true;
				float3 sdir     = rd;
				if (ior > 1.001) {
					float3 wo = -rd;
					float  nv = dot(n, wo);
					if (nv < 0.001) {
						n = normalize(n + wo * (0.001 - nv));
						if (dot(n, ng) < 0.001) {
							n = normalize(n + ng * (0.001 - dot(n, ng)));
						}
					}
					tangent_basis mbasis  = create_basis(n);
					float         malpha  = max(tex2.g * tex2.g, 0.001);
					float3        v_local = float3(dot(wo, mbasis.tangent), dot(wo, mbasis.binormal), max(dot(wo, n), 0.001));
					float3        h_local = sample_ggx_vndf(v_local, malpha, rnd(px, sample_index, dim_base + DIM_DIR, cache, frame),
					                                        rnd(px, sample_index, dim_base + DIM_DIR + 1, cache, frame));
					float3        h       = normalize(mbasis.tangent * h_local.x + mbasis.binormal * h_local.y + n * h_local.z);
					float         eta     = 1.0 / ior;
					if (!entering) {
						eta = ior;
					}
					float  cos_i = max(dot(wo, h), 0.0);
					float3 t     = refract_dir(rd, h, eta);
					if (rnd(px, sample_index, dim_base + DIM_SELECT, cache, frame) < fresnel_dielectric(cos_i, eta) || dot(t, t) == 0.0) {
						sdir    = reflect(rd, h);
						crosses = false;
						float sg = dot(sdir, ng);
						if (sg <= 0.0) {
							sdir = normalize(sdir + ng * (0.005 - sg)); // Keep reflection smoothly above geometric facet
						}
					}
					else {
						sdir = normalize(t);
						if (dot(sdir, ng) >= 0.0) {
							sdir = rd;
						}
					}
				}
				if (crosses) {
					if (entering) {
						medium_depth += 1;
						medium_sigma = (1.0 - tex2.r) * (1.0 - tex2.r) * 16.0;
						medium_color = texcolor;
					}
					else if (medium_depth > 0) {
						medium_depth -= 1;
					}
				}
				rd       = sdir;
				ro       = offset_ray(hit, ng, sdir);
				bsdf_pdf = -1.0; // Shadow rays stop at media boundaries, only this path reaches the light
				continue;
			}
#endif
		}

#ifdef _GRAINS
		if (grain_shade) {
			hit      = gh.pos;
			n        = gh.nor;
			ng       = gh.nor;
			texcolor = grain_color(grain_base, gh.id);
			// Rounded, partly polished grains: some glint, most stay matte
			float u = hash_unorm(hash_u32(gh.id + uint(14)));
			tex2    = float4(1.0, saturate(grain_rough * (0.45 + 0.5 * u)), grain_metal, 0.0);
		}
#endif

#ifdef _TRANSLUCENCY
		if (tex0.a < 1.0 && rnd(px, sample_index, dim_base + DIM_SELECT, cache, frame) > tex0.a) {
			tangent_basis sbasis = create_basis(rd);
			float3        sdir   = cos_weighted_direction(sbasis.tangent, sbasis.binormal, rd, rnd(px, sample_index, dim_base + DIM_DIR, cache, frame),
			                                              rnd(px, sample_index, dim_base + DIM_DIR + 1, cache, frame));
			rd                   = normalize(lerp(rd, sdir, tex2.g * tex2.g * 0.5));
			ro                   = offset_ray(hit, ng, rd);
			bsdf_pdf             = -1.0; // Shadow rays stop at translucent surfaces, only this path reaches the light
			continue;
		}
#endif

		if (normal_map && (size1.x > uint(1) || abs(tex1.r - 0.5) > 0.01 || abs(tex1.g - 0.5) > 0.01)) {
			tangent_basis uv_basis = create_uv_basis_edges(obj_to_world * e1, obj_to_world * e2, uv0, uv1, uv2, n);
			float3        uv_t     = uv_basis.tangent;
			float3        uv_b     = uv_basis.binormal;
			if (back_face) {
				uv_b = -uv_b;
			}

			float3 tn = normalize(tex1.rgb * 2.0 - 1.0);
			n         = normalize(uv_t * tn.x - uv_b * tn.y + n * tn.z);

			if (dot(n, ng) < 0.0001) {
				n = normalize(n + ng * (0.0001 - dot(n, ng)));
			}
		}

		float3 wo    = -rd;
		float  ndotv = dot(n, wo);
		if (ndotv < 0.001) {
			if (i > lead) {
				break;
			}
			n           = normalize(n + wo * (0.001 - ndotv));
			float ndotg = dot(n, ng);
			if (ndotg < 0.001) {
				n = normalize(n + ng * (0.001 - ndotg));
			}
			ndotv = max(dot(n, wo), 0.001);
		}

		float3 albedo         = surface_albedo(texcolor, tex2.b);
		float3 f0             = surface_specular(texcolor, tex2.b);
		float  roughness      = tex2.g;
		float3 spec_weight    = spec_directional_albedo(f0, ndotv, roughness);
		float3 diffuse_weight = albedo * (1.0 - spec_weight);

		float ls              = luma(spec_weight);
		float ld              = luma(diffuse_weight);
		float specular_chance = clamp(ls / max(ls + ld, 0.00001), 0.05, 0.995);

		float alpha    = max(roughness * roughness, 0.001);
		float alpha2   = alpha * alpha;
		float lambda_v = smith_lambda(ndotv, alpha2);

#ifdef _ENV_SAMPLING
		if (use_env) {
			env_sample light     = sample_env_rng(px, sample_index, dim_base + DIM_LIGHT, cache, frame, env_angle);
			float3     wl        = light.dir;
			float      pdf_light = light.pdf;
			if (pdf_light > 0.0 && dot(wl, ng) > 0.0) {
				float4 eval  = bsdf_eval(wl, n, wo, ndotv, diffuse_weight, f0, alpha2, lambda_v, specular_chance);
				float3 f_cos = eval.xyz;
				if (max(max(f_cos.r, f_cos.g), f_cos.b) > 0.0) {
					float3 shadow_origin = offset_ray(hit, ng, wl);
					bool   blocked       = false;
#ifdef _GRAINS
					if (grain_shade) {
						// Through the grains up to what the ray meets, past the sand mesh when leaving it
						ray sr;
						sr.origin    = shadow_origin;
						sr.direction = wl;
						sr.min       = 0.0001;
						sr.max       = 100.0;
						ray_query sq;
						ray_query_trace(sq, scene, sr);
						float t_limit = sr.max;
						if (ray_query_hit(sq)) {
							t_limit = ray_query_distance(sq);
						}
						grain_hit sh = trace_grains(shadow_origin, wl, grain_p0, grain_n, true, t_limit);
						blocked      = sh.state != 2;
						if (!blocked && ray_query_hit(sq)) {
							blocked = !grain_geometry(ray_query_geometry(sq)) ||
							          !leaving_mesh(ray_query_vertex(sq, 0), ray_query_vertex(sq, 1), ray_query_vertex(sq, 2),
							                        ray_query_barycentrics(sq), ray_query_object_to_world(sq), wl);
							shadow_origin = shadow_origin + wl * (t_limit + 0.0001);
						}
					}
#endif
					if (!blocked && !occluded(shadow_origin, wl)) {
						float3 env_col = env_radiance_uv(light.uv, env_str);
						float3 contrib = throughput * f_cos * env_col * (mis_weight(pdf_light, eval.w) / pdf_light);
#ifdef _VOLUMES
						if (has_volumes) {
							contrib *= gas_transmittance(shadow_origin, wl, px, sample_index, dim_base + 3301, has_volumes, has_fog);
						}
#endif
#ifdef _FOG
						if (!has_volumes && has_fog) {
							contrib *= exp(-fog_optical_depth(shadow_origin, wl, FOG_MAX_DIST));
						}
#endif
						accum += clamp(contrib, 0.0, 8.0);
					}
				}
			}
		}
#endif

#ifdef _GRAINS
		// Fast grain
		if (grain_shade) {
			grain_bounces += 1;
			if (grain_bounces >= GRAIN_BOUNCES) {
				break;
			}
		}
#endif

		if (i + 1 >= DEPTH) {
			break;
		}

		tangent_basis nbasis   = create_basis(n);
		float3        tangent  = nbasis.tangent;
		float3        binormal = nbasis.binormal;

#ifdef _TRANSLUCENCY
		float f = rnd(px, sample_index, dim_base + DIM_SELECT2, cache, frame);
#else
		float f = rnd(px, sample_index, dim_base + DIM_SELECT, cache, frame);
#endif
		float u1 = rnd(px, sample_index, dim_base + DIM_DIR, cache, frame);
		float u2 = rnd(px, sample_index, dim_base + DIM_DIR + 1, cache, frame);

		float next_ndoth = 0.0;
		float next_ndotl = 0.0;
		if (f < specular_chance) {
			float3 v_local = float3(dot(wo, tangent), dot(wo, binormal), ndotv);
			float3 h_local = sample_ggx_vndf(v_local, alpha, u1, u2);
			float3 l_local = reflect(-v_local, h_local);
			if (l_local.z <= 0.0) {
				break;
			}
			rd         = tangent * l_local.x + binormal * l_local.y + n * l_local.z;
			next_ndoth = max(h_local.z, 0.0);
			next_ndotl = l_local.z;

			float lambda_l   = smith_lambda(l_local.z, alpha2);
			float g2_over_g1 = (1.0 + lambda_v) / (1.0 + lambda_v + lambda_l);
			throughput *= f_schlick(f0, max(dot(v_local, h_local), 0.0)) * (g2_over_g1 / specular_chance);
		}
		else {
			rd         = cos_weighted_direction(tangent, binormal, n, u1, u2);
			next_ndotl = sqrt(max(0.0, 1.0 - u1));
			float3 h   = normalize(wo + rd);
			next_ndoth = max(dot(n, h), 0.0);
			throughput *= diffuse_weight / (1.0 - specular_chance);
		}

		if (dot(rd, ng) <= 0.0) {
			break;
		}
		if (max(max(throughput.r, throughput.g), throughput.b) <= 0.0) {
			break;
		}

#ifndef _FULL
#ifdef _ENV_SAMPLING
		if (i == 1) {
			float p_rr = clamp(max(max(throughput.r, throughput.g), throughput.b), 0.1, 0.95);
			if (p_rr < 0.95) {
				float u_rr = hash_unorm(pixel_hash(px, sample_index, dim_base + 577));
				if (u_rr > p_rr) {
					break;
				}
				throughput *= (1.0 / p_rr);
			}
		}
#endif
#endif

#ifdef _ROULETTE
		scatters += 1;
		if (scatters >= rr_start) {
			float rr = roulette(throughput, rnd(px, sample_index, dim_base + DIM_PER_BOUNCE + DIM_RR, cache, frame));
			if (rr == 0.0) {
				break;
			}
			throughput *= rr;
		}
#endif

		ro = offset_ray(hit, ng, rd);

#ifdef _ENV_SAMPLING
		bsdf_pdf = bsdf_pdf_from_ndoth(next_ndoth, next_ndotl, ndotv, alpha2, lambda_v, specular_chance);
#endif
	}
	return accum;
}

float3 shade_primary_subpaths(surface_frame sf, uint2 px, int base_sub_index, int count, sampler_cache cache, int frame,
                              float env_str, float env_angle, float uv_scale, bool hide_env, bool use_env, bool has_volumes, bool has_fog, bool has_matid) {
	float3 accum    = float3(0.0, 0.0, 0.0);
	float3 p_origin = sf.hit + sf.ng * 0.0001;
	float3 v_local  = float3(dot(sf.wo, sf.tangent), dot(sf.wo, sf.binormal), sf.ndotv);
	float  inv_spec = 1.0 / sf.specular_chance;
#ifdef _TRANSLUCENCY
	float3 diff_thru = sf.weight * (sf.diffuse_weight / (1.0 - sf.specular_chance));
#else
	float3 diff_thru = sf.diffuse_weight / (1.0 - sf.specular_chance);
#endif

	for (int sub = 0; sub < count; sub += 1) {
		int sample_index = base_sub_index + sub;
		int dim_base     = DIM_BOUNCE;
#ifdef _ENV_SAMPLING
		if (use_env) {
			env_sample light     = sample_env_rng(px, sample_index, dim_base + DIM_LIGHT, cache, frame, env_angle);
			float3     wl        = light.dir;
			float      pdf_light = light.pdf;
			if (pdf_light > 0.0 && dot(wl, sf.ng) > 0.0) {
				float4 eval  = bsdf_eval(wl, sf.n, sf.wo, sf.ndotv, sf.diffuse_weight, sf.f0, sf.alpha2, sf.lambda_v, sf.specular_chance);
				float3 f_cos = eval.xyz;
				if (max(max(f_cos.r, f_cos.g), f_cos.b) > 0.0) {
					if (!occluded(p_origin, wl)) {
						float3 env_col = env_radiance_uv(light.uv, env_str);
#ifdef _TRANSLUCENCY
						accum += clamp(sf.weight * f_cos * env_col * (mis_weight(pdf_light, eval.w) / pdf_light), 0.0, 8.0);
#else
						accum += clamp(f_cos * env_col * (mis_weight(pdf_light, eval.w) / pdf_light), 0.0, 8.0);
#endif
					}
				}
			}
		}
#endif
		if (1 >= DEPTH) {
			continue;
		}
#ifdef _TRANSLUCENCY
		float f = rnd(px, sample_index, dim_base + DIM_SELECT2, cache, frame);
#else
		float f = rnd(px, sample_index, dim_base + DIM_SELECT, cache, frame);
#endif
		float  u1         = rnd(px, sample_index, dim_base + DIM_DIR, cache, frame);
		float  u2         = rnd(px, sample_index, dim_base + DIM_DIR + 1, cache, frame);
		float3 rd;
		float3 throughput;
		float  next_ndoth;
		float  next_ndotl;
		if (f < sf.specular_chance) {
			float3 h_local = sample_ggx_vndf(v_local, sf.alpha, u1, u2);
			float3 l_local = reflect(-v_local, h_local);
			if (l_local.z <= 0.0) {
				continue;
			}
			rd               = sf.tangent * l_local.x + sf.binormal * l_local.y + sf.n * l_local.z;
			next_ndoth       = max(h_local.z, 0.0);
			next_ndotl       = l_local.z;
			float lambda_l   = smith_lambda(l_local.z, sf.alpha2);
			float g2_over_g1 = (1.0 + sf.lambda_v) / (1.0 + sf.lambda_v + lambda_l);
#ifdef _TRANSLUCENCY
			throughput       = sf.weight * f_schlick(sf.f0, max(dot(v_local, h_local), 0.0)) * (g2_over_g1 * inv_spec);
#else
			throughput       = f_schlick(sf.f0, max(dot(v_local, h_local), 0.0)) * (g2_over_g1 * inv_spec);
#endif
		}
		else {
			rd         = cos_weighted_direction(sf.tangent, sf.binormal, sf.n, u1, u2);
			next_ndotl = sqrt(max(0.0, 1.0 - u1));
			float3 h   = normalize(sf.wo + rd);
			next_ndoth = max(dot(sf.n, h), 0.0);
			throughput = diff_thru;
		}
		if (dot(rd, sf.ng) <= 0.0) {
			continue;
		}
		float max_thru = max(max(throughput.r, throughput.g), throughput.b);
		if (max_thru <= 0.0) {
			continue;
		}
#ifdef _FULL
		// Unbiased Sobol-stratified bounce-0 Russian roulette (keeps full 64 spp direct light)
		float p_rr0 = clamp(sqrt(max_thru), 0.25, 1.0);
		if (p_rr0 < 1.0) {
			float u_rr0 = rnd(px, sample_index, dim_base + DIM_RR, cache, frame);
			if (u_rr0 > p_rr0) {
				continue;
			}
			throughput *= (1.0 / p_rr0);
		}
#else
		// Diffuse-only Sobol-stratified bounce-0 RR (keeps Frame 1 glossy reflections untouched)
		if (f >= sf.specular_chance) {
			float p_rr0 = clamp(sqrt(max_thru), 0.3, 1.0);
			if (p_rr0 < 1.0) {
				float u_rr0 = rnd(px, sample_index, 15, cache, frame);
				if (u_rr0 > p_rr0) {
					continue;
				}
				throughput *= (1.0 / p_rr0);
			}
		}
#endif
#ifdef _ENV_SAMPLING
		float bpdf = bsdf_pdf_from_ndoth(next_ndoth, next_ndotl, sf.ndotv, sf.alpha2, sf.lambda_v, sf.specular_chance);
#else
		float bpdf = -1.0;
#endif
		accum += trace_path(px, sample_index, cache, frame, p_origin, rd, throughput, bpdf, 1, 1,
		                    env_str, env_angle, uv_scale, hide_env, use_env, has_volumes, has_fog, has_matid);
	}
	return accum;
}

#[compute, threads(8, 8, 1)]
void raytrace() {
	uint3 id  = dispatch_thread_id();
	uint2 dim = texture_size(render_target);
	// 2D super-tile workgroup swizzle (16x16 workgroups = 128x128 px) for L2 texture cache locality
	uint  gx      = id.x >> uint(3);
	uint  gy      = id.y >> uint(3);
	uint  gw      = (dim.x + uint(7)) >> uint(3);
	uint  gh      = (dim.y + uint(7)) >> uint(3);
	uint  lin     = gy * gw + gx;
	uint  ts      = uint(16);
	uint  band_id = lin / (gw * ts);
	uint  band_h  = min(ts, gh - band_id * ts);
	uint  in_band = lin - band_id * (gw * ts);
	uint  tile_x  = in_band / (ts * band_h);
	uint  in_tile = in_band - tile_x * (ts * band_h);
	uint  tile_w  = min(ts, gw - tile_x * ts);
	uint  ly_g    = in_tile / tile_w;
	uint  lx_g    = in_tile - ly_g * tile_w;
	uint  ngx     = tile_x * ts + lx_g;
	uint  ngy     = band_id * ts + ly_g;
	uint2 px      = uint2((ngx << uint(3)) | (id.x & uint(7)), (ngy << uint(3)) | (id.y & uint(7)));
	if (px.x >= dim.x || px.y >= dim.y) {
		return;
	}

	int           frame     = int(constant_buffer.eye.w);
	float3        eye_pos   = constant_buffer.eye.xyz;
	float2        inv_dim_2 = float2(2.0, 2.0) / float2(dim);
	float         env_str   = abs(constant_buffer.params0.x);
	float         env_angle = constant_buffer.params0.y;
	float         uv_scale  = constant_buffer.params0.z;
	bool          hide_env  = constant_buffer.params0.x < 0.0;
#ifdef _ENV_SAMPLING
	bool          use_env   = env_sampling();
#else
	bool          use_env   = false;
#endif
#ifdef _VOLUMES
	bool          has_volumes = constant_buffer.params1.y > 0.0;
#else
	bool          has_volumes = false;
#endif
#ifdef _FOG
	bool          has_fog = constant_buffer.params2.w > 0.0;
#else
	bool          has_fog = false;
#endif
#ifdef _FULL
	bool          has_matid = ((uint(constant_buffer.params1.z) >> uint(20)) & uint(1)) != uint(0);
#else
	bool          has_matid = false;
#endif
	sampler_cache cache = init_sampler(px, frame);

#ifndef _FULL
#ifdef _FAST
	int samples      = SAMPLES;
	int prev_samples = frame * SAMPLES;
	if (SAMPLES > 4) {
		int first_samples = 4;
		if (frame == 0) {
			samples      = first_samples;
			prev_samples = 0;
		}
		else {
			prev_samples = first_samples + (frame - 1) * SAMPLES;
		}
	}
	int total_samples = samples;
	int base_sample   = prev_samples;
#else
	int total_samples = SAMPLES;
	int base_sample   = frame * SAMPLES;
#endif
#else
	int total_samples = SAMPLES;
	int base_sample   = frame * SAMPLES;
#endif

	// Path-splitting at primary hit amortizes primary geometry/material texture reads
	// across multiple independent NEE + indirect sub-paths while keeping 8x primary AA/frame
	int split = 1;
#ifdef _FULL
	if (total_samples >= 64) {
		split = 8;
	}
	else if (total_samples >= 32) {
		split = 4;
	}
	else if (total_samples >= 8) {
		split = 2;
	}
#else
	if (total_samples >= 32) {
		split = 4;
	}
	else if (total_samples >= 8) {
		split = 2;
	}
#endif

#ifdef _DOF
	float4 lens = lens_focus();
	if (lens.w > 0.0) {
		split = 1;
	}
#endif
#ifdef _VOLUMES
	if (has_volumes || constant_buffer.params1.x != 0.0) {
		split = 1;
	}
#endif
#ifdef _FOG
	if (has_fog) {
		split = 1;
	}
#endif
#ifdef _GRAINS
	if ((int(constant_buffer.params0.w) >> 1) != 0) {
		split = 1;
	}
#endif

	int primary_samples = total_samples / split;
	int primary_base    = base_sample / split;
#ifndef _FULL
#ifdef _FAST
	if (SAMPLES > 4 && frame > 0) {
		primary_base = 4 + (frame - 1) * primary_samples;
	}
#endif
#endif

	float3 accum = float3(0.0, 0.0, 0.0);
	for (int p = 0; p < primary_samples; p += 1) {
		int primary_index = primary_base + p;
#ifdef _DOF
		ray    cr  = camera_ray(px, dim, primary_index, cache, frame, lens);
		float3 pro = cr.origin;
		float3 prd = cr.direction;
#else
		// AA
		float2 xy  = float2(px);
		xy.x += rnd(px, primary_index, 0, cache, frame);
		xy.y += rnd(px, primary_index, 1, cache, frame);
		float3 pro = eye_pos;
		float3 prd = camera_ray_direction(xy * inv_dim_2 - 1.0, eye_pos);
#endif
#ifdef _FULL
		if (split == 1) {
			accum += trace_path(px, base_sample + p, cache, frame, pro, prd, float3(1.0, 1.0, 1.0), -1.0, 0, 0,
			                    env_str, env_angle, uv_scale, hide_env, use_env, has_volumes, has_fog, has_matid);
			continue;
		}
#endif
		surface_frame sf = eval_primary_hit(pro, prd, uv_scale, env_str, env_angle, hide_env);
		if (sf.kind == 0) {
			accum += clamp(sf.emission, 0.0, 8.0) * float(split);
			continue;
		}
		if (sf.kind == 2) {
			accum += sf.emission * float(split);
			continue;
		}
		if (sf.kind == 3) {
			for (int sub = 0; sub < split; sub += 1) {
				accum += trace_path(px, base_sample + p * split + sub, cache, frame, pro, prd, float3(1.0, 1.0, 1.0), -1.0, 0, 0,
				                    env_str, env_angle, uv_scale, hide_env, use_env, has_volumes, has_fog, has_matid);
			}
			continue;
		}
		accum += shade_primary_subpaths(sf, px, base_sample + p * split, split, cache, frame,
		                                env_str, env_angle, uv_scale, hide_env, use_env, has_volumes, has_fog, has_matid);
	}

#ifndef _FULL
#ifdef _FAST
	accum        = accum / float(samples);
	float3 color = accum;
	if (frame > 0) {
		float4 target = render_target[px];
		float  a      = float(samples) / float(prev_samples + samples);
		color         = lerp(target.xyz, accum, a);
	}
#else
	accum        = accum / float(SAMPLES);
	float3 color = accum;
	if (frame > 0) {
		float4 target = render_target[px];
		float  a      = 1.0 / (constant_buffer.eye.w + 1.0);
		color         = lerp(target.xyz, accum, a);
	}
#endif
#else
	accum        = accum / float(SAMPLES);
	float3 color = accum;
	if (frame > 0) {
		float4 target = render_target[px];
		float  a      = 1.0 / (constant_buffer.eye.w + 1.0);
		color         = lerp(target.xyz, accum, a);
	}
#endif

	render_target[px] = float4(color, 1.0);
}
