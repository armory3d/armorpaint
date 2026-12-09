
cbuffer constants {
	float4 p0; // x: N, y: patch_size, z: time, w: wind_speed
	float4 p1; // x: wind_dir_x, y: wind_dir_y, z: amplitude, w: choppiness
	float4 p2; // x: stage_or_axis, y: sub_size_or_dt, z: damping, w: foam_scale
	float4 p3; // x: ocean_min_x, y: ocean_min_y, z: ocean_size_x, w: ocean_size_y
	float4 p4; // x: ocean_z, y: body_count, z: seed, w: shore_depth
	float4 p5; // x: alignment, y: wake_strength, z: phys_res, w: flags (bit 0 = first substep, bit 1 = has_depth)
};

#ifdef _H0
tex2d<rgba128> target;
#endif

#ifdef _SPECTRUM
tex2d<rgba128> target;
tex2d          h0_tex;
#endif

#ifdef _FFT
tex2d<rgba128> target;
tex2d          src_tex;
#endif

#ifdef _WAKE
tex2d<rgba128> target;
tex2d          wake_tex;
tex2d          spec_a_tex;
tex2d          depth_tex;
tex2d          bodies_tex;
#endif

#ifdef _PACK
tex2d<rgba64> target;
tex2d         spec_a_tex;
tex2d         spec_b_tex;
tex2d         wake_tex;
tex2d         depth_tex;
#endif

#ifdef _PHYS
tex2d<rgba128> target;
tex2d          spec_a_tex;
tex2d          spec_b_tex;
tex2d          wake_tex;
tex2d          depth_tex;
#endif

const float PI      = 3.14159265359;
const float PI2     = 6.28318530718;
const float GRAVITY = 9.81;

float2 cmul(float2 a, float2 b) {
	return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

#ifdef _H0
uint hash_u32(uint x) {
	x = (x ^ uint(61)) ^ (x >> uint(16));
	x = x * uint(9);
	x = x ^ (x >> uint(4));
	x = x * uint(668265261);
	x = x ^ (x >> uint(15));
	return x;
}

float rand01(uint x, uint y, uint salt) {
	uint h = hash_u32(x * uint(374761393) + y * uint(668265263) + salt * uint(1442695041));
	return (float(h >> uint(8)) + 0.5) / 16777216.0;
}

float2 spectrum_h0(int mx, int my, int n, uint seed) {
	if (mx == 0 && my == 0) {
		return float2(0.0, 0.0);
	}
	float  patch = max(constants.p0.y, 0.1);
	float2 kv    = float2(float(mx), float(my)) * (PI2 / patch);
	float  k2    = dot(kv, kv);
	float  k     = sqrt(k2);
	float  wind  = max(constants.p0.w, 0.1);
	float2 wdir  = normalize(float2(constants.p1.x, constants.p1.y));
	float  l_max = (wind * wind) / GRAVITY;
	float  l_min = patch / (float(n) * 1.5);

	float kw    = dot(kv / k, wdir);
	float align = max(constants.p5.x, 0.5);
	float dir   = pow(abs(kw), 2.0 * align);
	// Suppress waves traveling opposite the wind while keeping natural cross-swell
	if (kw < 0.0) {
		dir = dir * 0.2;
	}
	dir = dir + 0.06;

	// Phillips base with capillary high-k rolloff
	float kL  = k * l_max;
	float ph  = exp(-1.0 / max(kL * kL, 0.000001)) / (k2 * k2);
	ph        = ph * exp(-k2 * l_min * l_min);

	// JONSWAP peak enhancement factor around dominant wind frequency
	float omega   = sqrt(GRAVITY * k);
	float omega_p = 0.855 * GRAVITY / wind;
	float sigma   = 0.09;
	if (omega <= omega_p) {
		sigma = 0.07;
	}
	float r_peak  = exp(-((omega - omega_p) * (omega - omega_p)) / max(2.0 * sigma * sigma * omega_p * omega_p, 0.000001));
	float jonswap = pow(2.2, r_peak);

	// Scale by dk so wave RMS scales cleanly with patch size and is independent of FFT resolution N
	float dk  = PI2 / patch;
	float amp = constants.p1.z * 0.04 * dk;
	float p   = amp * amp * ph * jonswap * dir;

	uint  ux = uint((mx + n) % n);
	uint  uy = uint((my + n) % n);
	float u1 = max(rand01(ux, uy, seed + uint(1)), 0.000001);
	float u2 = rand01(ux, uy, seed + uint(2));
	float g  = sqrt(-2.0 * log(u1));
	float2 xi = float2(g * cos(PI2 * u2), g * sin(PI2 * u2));
	return xi * (sqrt(max(p, 0.0)) * 0.70710678);
}

#[compute, threads(8, 8, 1)]
void ocean_h0() {
	uint3 id  = dispatch_thread_id();
	uint2 dim = texture_size(target);
	if (id.x >= dim.x || id.y >= dim.y) {
		return;
	}
	int    n    = int(dim.x);
	int    half = n / 2;
	int    mx   = int(id.x) - half;
	int    my   = int(id.y) - half;
	uint   seed = uint(max(constants.p4.z, 0.0)) * uint(7919) + uint(17);
	float2 h0   = spectrum_h0(mx, my, n, seed);
	// Store conjugate h0(-k) in ba so _SPECTRUM needs no cross-texel read
	int    nmx  = -mx;
	int    nmy  = -my;
	if (nmx == half) {
		nmx = -half;
	}
	if (nmy == half) {
		nmy = -half;
	}
	float2 h0m     = spectrum_h0(nmx, nmy, n, seed);
	target[id.xy]  = float4(h0.x, h0.y, h0m.x, -h0m.y);
}
#endif

#ifdef _SPECTRUM
#[compute, threads(8, 8, 1)]
void ocean_spectrum() {
	uint3 id  = dispatch_thread_id();
	uint2 dim = texture_size(target);
	if (id.x >= dim.x || id.y >= dim.y) {
		return;
	}
	int    n     = int(dim.x);
	int    half  = n / 2;
	int    mx    = int(id.x) - half;
	int    my    = int(id.y) - half;
	float  patch = max(constants.p0.y, 0.1);
	float2 kv    = float2(float(mx), float(my)) * (PI2 / patch);
	float  k     = length(kv);
	float  omega = sqrt(GRAVITY * k);
	float  phase = omega * constants.p0.z;
	float2 epos  = float2(cos(phase), sin(phase));
	float2 eneg  = float2(epos.x, -epos.y);

	float4 h0_data = h0_tex[id.xy];
	float2 h0_p    = h0_data.xy;
	float2 h0_m    = h0_data.zw; // Already conjugated h0*(-k)
	float2 ht_p    = cmul(h0_p, epos);
	float2 ht_m    = cmul(h0_m, eneg);
	float2 ht      = ht_p + ht_m;

	// Pack two complex fields per RGBA128 texture:
	// pass 0: (h, Dx)    pass 1: (Dy, vz)
	int pass_id = int(constants.p2.x + 0.5);
	if (pass_id == 0) {
		float2 dx = float2(0.0, 0.0);
		if (k > 0.00001) {
			// +i * (kx / k) * ht pinches wave crests and widens troughs
			float s = kv.x / k;
			dx      = float2(-ht.y * s, ht.x * s);
		}
		target[id.xy] = float4(ht.x, ht.y, dx.x, dx.y);
	}
	else {
		float2 dy = float2(0.0, 0.0);
		if (k > 0.00001) {
			float s = kv.y / k;
			dy      = float2(-ht.y * s, ht.x * s);
		}
		// d/dt (ht_p + ht_m) = i * omega * (ht_p - ht_m)
		float2 diff   = ht_p - ht_m;
		float2 vz     = float2(-diff.y * omega, diff.x * omega);
		target[id.xy] = float4(dy.x, dy.y, vz.x, vz.y);
	}
}
#endif

#ifdef _FFT
// Dual-complex Stockham auto-sort radix-2 IFFT (no shared memory, no bit-reversal)
#[compute, threads(8, 8, 1)]
void ocean_fft() {
	uint3 id  = dispatch_thread_id();
	uint2 dim = texture_size(target);
	if (id.x >= dim.x || id.y >= dim.y) {
		return;
	}
	int axis = int(constants.p2.x + 0.5); // 0 = horizontal, 1 = vertical
	int p    = int(constants.p2.y + 0.5); // 1, 2, 4, ..., N/2
	int n    = int(dim.x);
	int half = n / 2;

	int idx = int(id.x);
	if (axis == 1) {
		idx = int(id.y);
	}
	int q   = idx % p;
	int j   = idx / (p * 2);
	int top = (idx / p) % 2;
	int in0 = j * p + q;
	int in1 = in0 + half;

	uint2 c0 = uint2(uint(in0), id.y);
	uint2 c1 = uint2(uint(in1), id.y);
	if (axis == 1) {
		c0 = uint2(id.x, uint(in0));
		c1 = uint2(id.x, uint(in1));
	}

	float4 v0    = src_tex[c0];
	float4 v1    = src_tex[c1];
	float  angle = PI2 * float(q) / float(p * 2); // +2pi for IFFT
	float2 tw    = float2(cos(angle), sin(angle));
	float2 t_ab  = cmul(tw, v1.xy);
	float2 t_cd  = cmul(tw, v1.zw);

	if (top == 0) {
		target[id.xy] = float4(v0.x + t_ab.x, v0.y + t_ab.y, v0.z + t_cd.x, v0.w + t_cd.y);
	}
	else {
		target[id.xy] = float4(v0.x - t_ab.x, v0.y - t_ab.y, v0.z - t_cd.x, v0.w - t_cd.y);
	}
}
#endif

#ifdef _WAKE
float3 quat_rotate_inv(float4 q, float3 v) {
	float3 qv = float3(-q.x, -q.y, -q.z);
	float3 t  = cross(qv, v) * 2.0;
	return v + t * q.w + cross(qv, t);
}

float fft_sign(uint x, uint y) {
	if (((x + y) & uint(1)) != uint(0)) {
		return -1.0;
	}
	return 1.0;
}

// 2D damped wave equation with rigid body wakes/splashes, static shore reflections, and sponge edges
#[compute, threads(8, 8, 1)]
void ocean_wake() {
	uint3 id  = dispatch_thread_id();
	uint2 dim = texture_size(target);
	if (id.x >= dim.x || id.y >= dim.y) {
		return;
	}
	int w = int(dim.x);
	int h = int(dim.y);
	int x = int(id.x);
	int y = int(id.y);

	float4 cur   = wake_tex[id.xy];
	float  eta   = cur.r;
	float  prev  = cur.g;
	float  foam  = cur.b;
	float  psub  = cur.a;
	int    flags = int(constants.p5.w + 0.5);
	bool   has_d = (flags & 2) != 0;

	// Solid shore / obstacle cells reflect wakes (depth <= 0)
	float depth = 100.0;
	if (has_d) {
		depth = depth_tex[id.xy].r;
	}
	if (depth <= 0.0) {
		target[id.xy] = float4(0.0, 0.0, foam * 0.96, 0.0);
		return;
	}

	int x0 = max(x - 1, 0);
	int x1 = min(x + 1, w - 1);
	int y0 = max(y - 1, 0);
	int y1 = min(y + 1, h - 1);

	float e_l = wake_tex[uint2(uint(x0), id.y)].r;
	float e_r = wake_tex[uint2(uint(x1), id.y)].r;
	float e_d = wake_tex[uint2(id.x, uint(y0))].r;
	float e_u = wake_tex[uint2(id.x, uint(y1))].r;
	if (has_d) {
		if (depth_tex[uint2(uint(x0), id.y)].r <= 0.0) {
			e_l = eta;
		}
		if (depth_tex[uint2(uint(x1), id.y)].r <= 0.0) {
			e_r = eta;
		}
		if (depth_tex[uint2(id.x, uint(y0))].r <= 0.0) {
			e_d = eta;
		}
		if (depth_tex[uint2(id.x, uint(y1))].r <= 0.0) {
			e_u = eta;
		}
	}

	float dt     = max(constants.p2.y, 0.0001);
	float cell_x = constants.p3.z / float(w);
	float cell_y = constants.p3.w / float(h);
	float cell   = max(min(cell_x, cell_y), 0.001);
	// Shallow-water wave speed c = sqrt(g * min(depth, 2.0)), clamped by CFL stability bound
	float c_phys = sqrt(GRAVITY * min(max(depth, 0.05), 2.5));
	float c      = min(c_phys, 0.42 * cell / dt);
	float alpha  = (c * dt / cell) * (c * dt / cell);
	float lap    = (e_l + e_r + e_d + e_u) - 4.0 * eta;

	// Sponge absorbing layer along the outer 8% border
	float2 uv     = (float2(float(x), float(y)) + float2(0.5, 0.5)) / float2(float(w), float(h));
	float  edge   = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
	float  sponge = smoothstep(0.0, 0.08, edge);
	float  damp   = exp(-(constants.p2.z + (1.0 - sponge) * 14.0) * dt);

	float next_eta = (2.0 * eta - prev + alpha * lap) * damp;
	float next_foam = foam * exp(-dt * 1.4);

	// Spectral surface height at this texel (tiling patch_size across ocean bounds)
	uint2  sdim   = texture_size(spec_a_tex);
	float  patch  = max(constants.p0.y, 0.1);
	float2 suv    = frac(uv * float2(constants.p3.z / patch, constants.p3.w / patch));
	uint2  scoord = uint2(uint(floor(suv.x * float(sdim.x))) % sdim.x, uint(floor(suv.y * float(sdim.y))) % sdim.y);
	float  spec_h = spec_a_tex[scoord].r * fft_sign(scoord.x, scoord.y);
	float  surf_z = constants.p4.x + spec_h + eta;

	// Stamp active rigid bodies & fracture chunks into wake height and foam
	float  wx         = constants.p3.x + uv.x * constants.p3.z;
	float  wy         = constants.p3.y + uv.y * constants.p3.w;
	int    body_count = int(constants.p4.y + 0.5);
	float  total_sub  = 0.0;
	float  impulse    = 0.0;
	float  wake_foam  = 0.0;
	float  w_str      = constants.p5.y;

	for (int b = 0; b < body_count; b += 1) {
		float4 r0 = bodies_tex[uint2(uint(b), uint(0))]; // pos.xyz, type (0=sphere, 1=box)
		float4 r1 = bodies_tex[uint2(uint(b), uint(1))]; // half.xyz (radius in x for sphere), 0
		float4 r2 = bodies_tex[uint2(uint(b), uint(2))]; // rot quat xyzw
		float4 r3 = bodies_tex[uint2(uint(b), uint(3))]; // vel.xyz, speed

		float3 rel = float3(wx - r0.x, wy - r0.y, surf_z - r0.z);
		float  rad = length(r1.xyz) + cell;
		if (dot(rel.xy, rel.xy) > rad * rad) {
			continue;
		}

		float inside = 0.0;
		float sub_d  = 0.0;
		if (r0.w < 0.5) {
			// Sphere
			float r   = max(r1.x, 0.01);
			float d2  = dot(rel.xy, rel.xy);
			if (d2 < r * r) {
				float dz_s = sqrt(max(r * r - d2, 0.0));
				float z_lo = r0.z - dz_s;
				float z_hi = r0.z + dz_s;
				if (surf_z > z_lo && r0.z - r < surf_z + 0.25 * r) {
					sub_d  = clamp((min(surf_z, z_hi) - z_lo) / (2.0 * r), 0.0, 1.0);
					inside = smoothstep(r, r * 0.5, sqrt(d2));
				}
			}
		}
		else {
			// Oriented box: project texel at surface height into box local frame
			float3 loc = quat_rotate_inv(r2, rel);
			float3 hx  = max(r1.xyz, float3(0.01, 0.01, 0.01));
			float  dx  = 1.0 - abs(loc.x) / (hx.x + cell * 0.5);
			float  dy  = 1.0 - abs(loc.y) / (hx.y + cell * 0.5);
			float  dz  = 1.0 - abs(loc.z) / (hx.z + cell * 0.5);
			if (dx > 0.0 && dy > 0.0 && dz > -0.35) {
				inside = clamp(min(dx, dy) * 3.0, 0.0, 1.0);
				sub_d  = clamp((hx.z - loc.z) / (2.0 * hx.z), 0.0, 1.0);
			}
		}

		if (inside > 0.0 && sub_d > 0.0) {
			float sub = inside * sub_d;
			total_sub = total_sub + sub;
			// Horizontal Kelvin V-wake bow wave (push ahead, trough behind) + gentle vertical splash
			float  hspd = length(r3.xy);
			float  bow  = 0.0;
			if (hspd > 0.05) {
				float2 hdir = r3.xy / hspd;
				float  proj = dot(normalize(rel.xy + float2(0.0001, 0.0001)), hdir);
				bow         = proj * min(hspd, 6.0) * 0.032;
			}
			float splash = clamp(-r3.z, -5.0, 5.0) * 0.042;
			impulse      = impulse + (splash + bow) * inside * dt * w_str;
			// Concentrate foam along the hull waterline perimeter & turbulent bow rather than a solid disk
			float rim    = inside * (1.0 - inside * 0.65) + 0.14 * inside;
			wake_foam    = wake_foam + (min(r3.w, 6.0) * 0.16 + abs(r3.z) * 0.22) * rim * dt * 1.9 * w_str;
		}
	}

	// Displacement coupling: gentle velocity kick when body submergence changes
	bool first_sub = (flags & 1) != 0;
	if (first_sub && body_count > 0) {
		float dsub = clamp(total_sub - psub, -0.35, 0.35);
		next_eta   = next_eta - dsub * 0.018 * w_str;
		wake_foam  = wake_foam + abs(dsub) * 0.32 * w_str;
	}
	else {
		total_sub = psub;
	}

	next_eta = clamp(next_eta + impulse, -0.32, 0.32);
	// Steep wake ripples also generate delicate breaking foam edges
	float wake_slope = abs(e_r - e_l) + abs(e_u - e_d);
	next_foam        = clamp(next_foam + wake_foam + max(wake_slope - 0.045, 0.0) * dt * 3.0, 0.0, 1.0);

	target[id.xy] = float4(next_eta, eta, next_foam, total_sub);
}
#endif

float fft_sign_p(uint x, uint y) {
	if (((x + y) & uint(1)) != uint(0)) {
		return -1.0;
	}
	return 1.0;
}

#ifdef _PACK
float4 sample_spec_disp(int x, int y, int n, float chop, float shore_atten) {
	uint ux = uint((x + n) % n);
	uint uy = uint((y + n) % n);
	float s = fft_sign_p(ux, uy) * shore_atten;
	float4 a = spec_a_tex[uint2(ux, uy)];
	float4 b = spec_b_tex[uint2(ux, uy)];
	return float4(a.z * s * chop, b.x * s * chop, a.x * s, b.z * s); // Dx, Dy, Dz, vz
}

float4 sample_wake_bilerp(float2 uv, uint2 wdim) {
	float2 p  = uv * float2(float(wdim.x), float(wdim.y)) - float2(0.5, 0.5);
	int    x0 = clamp(int(floor(p.x)), 0, int(wdim.x) - 1);
	int    y0 = clamp(int(floor(p.y)), 0, int(wdim.y) - 1);
	int    x1 = min(x0 + 1, int(wdim.x) - 1);
	int    y1 = min(y0 + 1, int(wdim.y) - 1);
	float  fx = clamp(p.x - floor(p.x), 0.0, 1.0);
	float  fy = clamp(p.y - floor(p.y), 0.0, 1.0);
	float4 a  = wake_tex[uint2(uint(x0), uint(y0))];
	float4 b  = wake_tex[uint2(uint(x1), uint(y0))];
	float4 c  = wake_tex[uint2(uint(x0), uint(y1))];
	float4 d  = wake_tex[uint2(uint(x1), uint(y1))];
	return lerp(lerp(a, b, fx), lerp(c, d, fx), fy);
}

float sample_depth_bilerp(float2 uv, uint2 wdim) {
	float2 p  = uv * float2(float(wdim.x), float(wdim.y)) - float2(0.5, 0.5);
	int    x0 = clamp(int(floor(p.x)), 0, int(wdim.x) - 1);
	int    y0 = clamp(int(floor(p.y)), 0, int(wdim.y) - 1);
	int    x1 = min(x0 + 1, int(wdim.x) - 1);
	int    y1 = min(y0 + 1, int(wdim.y) - 1);
	float  fx = clamp(p.x - floor(p.x), 0.0, 1.0);
	float  fy = clamp(p.y - floor(p.y), 0.0, 1.0);
	float  a  = depth_tex[uint2(uint(x0), uint(y0))].r;
	float  b  = depth_tex[uint2(uint(x1), uint(y0))].r;
	float  c  = depth_tex[uint2(uint(x0), uint(y1))].r;
	float  d  = depth_tex[uint2(uint(x1), uint(y1))].r;
	return lerp(lerp(a, b, fx), lerp(c, d, fx), fy);
}

// Packs high-res tangent-space detail normal (rg), foam (b), and crest/shore height (a) into RGBA64.
// Uses residual high-frequency slope (full FFT slope minus coarse mesh-scale slope) so path-traced
// shading combines macro vertex normals with crisp micro-wave glints without double-counting slopes.
#[compute, threads(8, 8, 1)]
void ocean_pack() {
	uint3 id  = dispatch_thread_id();
	uint2 dim = texture_size(target);
	if (id.x >= dim.x || id.y >= dim.y) {
		return;
	}
	uint2 sdim  = texture_size(spec_a_tex);
	int   sn    = int(sdim.x);
	float chop  = constants.p1.w;
	float patch = max(constants.p0.y, 0.1);
	float dx_w  = patch / float(sn);
	int   flags = int(constants.p5.w + 0.5);
	bool  has_d = (flags & 2) != 0;

	float2 uv  = (float2(float(id.x), float(id.y)) + float2(0.5, 0.5)) / float2(float(dim.x), float(dim.y));
	float2 suv = frac(uv * float2(constants.p3.z / patch, constants.p3.w / patch));
	int    sx  = int(floor(suv.x * float(sn))) % sn;
	int    sy  = int(floor(suv.y * float(sn))) % sn;

	uint2 wdim  = texture_size(wake_tex);
	float depth = 100.0;
	if (has_d) {
		depth = sample_depth_bilerp(uv, wdim);
	}
	float shore_d = max(constants.p4.w, 0.05);
	float atten   = 1.0;
	float sfoam   = 0.0;
	if (has_d) {
		atten = 0.35 + 0.65 * smoothstep(0.0, shore_d, max(depth, 0.0));
		if (depth > -0.15 && depth < shore_d * 0.85) {
			sfoam = clamp(1.0 - max(depth, 0.0) / (shore_d * 0.85), 0.0, 1.0) * 0.92;
		}
	}

	float4 d_c = sample_spec_disp(sx, sy, sn, chop, atten);
	float4 d_l = sample_spec_disp(sx - 1, sy, sn, chop, atten);
	float4 d_r = sample_spec_disp(sx + 1, sy, sn, chop, atten);
	float4 d_d = sample_spec_disp(sx, sy - 1, sn, chop, atten);
	float4 d_u = sample_spec_disp(sx, sy + 1, sn, chop, atten);

	// Coarse mesh-scale slope so we only put high-frequency residual detail in the normal map
	int    mstep  = max(int(floor(float(sn) / max(constants.p5.z, 16.0) + 0.5)), 1);
	float4 m_l    = sample_spec_disp(sx - mstep, sy, sn, chop, atten);
	float4 m_r    = sample_spec_disp(sx + mstep, sy, sn, chop, atten);
	float4 m_d    = sample_spec_disp(sx, sy - mstep, sn, chop, atten);
	float4 m_u    = sample_spec_disp(sx, sy + mstep, sn, chop, atten);

	// Smoothly interpolated wake height + central difference gradient
	float2 wstep = float2(1.0 / float(wdim.x), 1.0 / float(wdim.y));
	float4 wk    = sample_wake_bilerp(uv, wdim);
	float  w_l   = sample_wake_bilerp(uv - float2(wstep.x, 0.0), wdim).r;
	float  w_r   = sample_wake_bilerp(uv + float2(wstep.x, 0.0), wdim).r;
	float  w_d   = sample_wake_bilerp(uv - float2(0.0, wstep.y), wdim).r;
	float  w_u   = sample_wake_bilerp(uv + float2(0.0, wstep.y), wdim).r;
	float  w_dx  = constants.p3.z / float(wdim.x);
	float  w_dy  = constants.p3.w / float(wdim.y);

	// Full displaced-surface Jacobian & slope
	float inv2dx = 0.5 / dx_w;
	float dDx_dx = (d_r.x - d_l.x) * inv2dx;
	float dDy_dx = (d_r.y - d_l.y) * inv2dx;
	float dDz_dx = (d_r.z - d_l.z) * inv2dx;
	float dDx_dy = (d_u.x - d_d.x) * inv2dx;
	float dDy_dy = (d_u.y - d_d.y) * inv2dx;
	float dDz_dy = (d_u.z - d_d.z) * inv2dx;

	// Macro slope represented by the displaced mesh vertices
	float inv2mx = 0.5 / (dx_w * float(mstep));
	float mDz_dx = (m_r.z - m_l.z) * inv2mx;
	float mDz_dy = (m_u.z - m_d.z) * inv2mx;

	// High-frequency residual slope + crisp wake ripple detail
	float w_sx = (w_r - w_l) / (2.0 * w_dx);
	float w_sy = (w_u - w_d) / (2.0 * w_dy);
	float r_sx = (dDz_dx - mDz_dx) + w_sx * 0.55;
	float r_sy = (dDz_dy - mDz_dy) + w_sy * 0.55;

	float3 nor = normalize(float3(-r_sx, -r_sy, 1.0));

	// Jacobian determinant: values < 1 indicate wave folding / breaking whitecaps
	float jxx       = 1.0 + dDx_dx;
	float jyy       = 1.0 + dDy_dy;
	float jacobian  = jxx * jyy - dDx_dy * dDy_dx;
	float fold_foam = clamp((0.78 - jacobian) * constants.p2.w * 0.55, 0.0, 1.0);
	float total_h   = d_c.z + wk.r;
	float foam      = clamp(max(fold_foam, max(wk.b, sfoam)), 0.0, 1.0);

	// Encode detail normal xy in [0, 1], foam in b, normalized crest height in a
	target[id.xy] = float4(nor.x * 0.5 + 0.5, nor.y * 0.5 + 0.5, foam, clamp(total_h * 0.5 + 0.5, 0.0, 1.0));
}
#endif

#ifdef _PHYS
float4 sample_spec_disp(int x, int y, int n, float chop, float shore_atten) {
	uint ux = uint((x + n) % n);
	uint uy = uint((y + n) % n);
	float s = fft_sign_p(ux, uy) * shore_atten;
	float4 a = spec_a_tex[uint2(ux, uy)];
	float4 b = spec_b_tex[uint2(ux, uy)];
	return float4(a.z * s * chop, b.x * s * chop, a.x * s, b.z * s); // Dx, Dy, Dz, vz
}

// Downsamples combined displacement (Dx, Dy, Dz + eta) and vertical velocity (vz + veta) for CPU physics & mesh
#[compute, threads(8, 8, 1)]
void ocean_phys() {
	uint3 id  = dispatch_thread_id();
	uint2 dim = texture_size(target);
	if (id.x >= dim.x || id.y >= dim.y) {
		return;
	}
	uint2 sdim = texture_size(spec_a_tex);
	uint2 wdim = texture_size(wake_tex);
	int   n    = int(sdim.x);
	float chop = constants.p1.w;
	int   flags = int(constants.p5.w + 0.5);
	bool  has_d = (flags & 2) != 0;

	// Map grid node (0..dim-1) across the full [0, 1] ocean bounds so boundary vertices match exact edges
	float2 uv = float2(float(id.x), float(id.y)) / max(float2(float(dim.x) - 1.0, float(dim.y) - 1.0), float2(1.0, 1.0));

	// Spectral tile UV repeats seamlessly across the ocean domain according to patch_size
	float  patch = max(constants.p0.y, 0.1);
	float2 suv   = frac(uv * float2(constants.p3.z / patch, constants.p3.w / patch));
	int    sx    = int(floor(suv.x * float(n))) % n;
	int    sy    = int(floor(suv.y * float(n))) % n;

	uint2 wxy = uint2(min(uint(floor(uv.x * float(wdim.x))), wdim.x - uint(1)),
	                  min(uint(floor(uv.y * float(wdim.y))), wdim.y - uint(1)));

	float atten = 1.0;
	if (has_d) {
		float depth = depth_tex[wxy].r;
		atten       = 0.35 + 0.65 * smoothstep(0.0, max(constants.p4.w, 0.05), max(depth, 0.0));
	}

	float4 sd  = sample_spec_disp(sx, sy, n, chop, atten);
	float4 wk  = wake_tex[wxy];
	float  dt  = max(constants.p2.y, 0.0001);
	float  vwz = (wk.r - wk.g) / dt;

	target[id.xy] = float4(sd.x, sd.y, sd.z + wk.r, sd.w + vwz);
}
#endif
