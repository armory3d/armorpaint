
#include "global.h"

void viewport_scale_to_bounds(f32 bounds) {
	mesh_object_t *po    = context_main_object();
	bool           moved = false;
	for (i32 i = 0; i < po->base->children->length; ++i) {
		object_t *c = po->base->children->buffer[i];
		if (c->transform->loc.x != 0.0f || c->transform->loc.y != 0.0f || c->transform->loc.z != 0.0f) {
			c->transform->loc = (vec4_t){0, 0, 0, 1.0};
			transform_build_matrix(c->transform);
			moved = true;
		}
	}
	if (moved && g_context->merged_object != NULL) {
		util_mesh_transform_changed();
	}

	mesh_data_t *md            = g_context->merged_object == NULL ? po->data : g_context->merged_object->data;
	vec4_t       aabb          = mesh_data_calculate_aabb(md);
	f32          r             = math_sqrt(aabb.x * aabb.x + aabb.y * aabb.y + aabb.z * aabb.z);
	po->base->transform->scale = (vec4_t){bounds / (float)r, bounds / (float)r, bounds / (float)r, 1.0};
	po->base->transform->loc   = (vec4_t){0, 0, 0, 1.0};
	transform_build_matrix(po->base->transform);
}

void viewport_reset() {
	camera_object_t *cam = scene_camera;
	for (i32 i = 0; i < _scene_raw->objects->length; ++i) {
		object_desc_t *o = _scene_raw->objects->buffer[i];
		if (string_equals(o->type, "camera_object")) {
			cam->base->transform->local = mat4_from_f32_array(o->transform, 0);
			transform_decompose(cam->base->transform);
			cam->data->fov = g_config->camera_fov;
			vec4_t look    = camera_object_look(cam);
			f32    d       = vec4_dot(vec4_mult(cam->base->transform->loc, -1.0), look);
			transform_move(cam->base->transform, look, d - d * math_tan(0.69 / 2.0) / math_tan(cam->data->fov / 2.0));
			g_context->camera_type = 0;
			cam->data->ortho       = NULL;
			camera_object_build_proj(cam, -1.0);
			g_context->ddirty = 2;
			camera_reset(-1);
			transform_t *t = context_main_object()->base->transform;
			transform_reset(t);
			transform_build_matrix(t);
			render_path_raytrace_ready = false;
			break;
		}
	}
}

void viewport_set_view(f32 x, f32 y, f32 z, f32 rx, f32 ry, f32 rz) {
	g_context->paint_object->base->transform->rot   = (quat_t){0, 0, 0, 1};
	g_context->paint_object->base->transform->dirty = true;
	camera_object_t *cam                            = scene_camera;
	f32              dist                           = vec4_len(cam->base->transform->loc);
	cam->base->transform->loc                       = (vec4_t){x * dist, y * dist, z * dist, 1.0};
	cam->base->transform->rot                       = quat_from_euler(rx, ry, rz);
	transform_build_matrix(cam->base->transform);
	camera_object_build_proj(cam, -1.0);
	g_context->ddirty = 2;
	camera_reset(g_context->view_index_last);
	render_path_raytrace_ready = false;
}

void viewport_orbit(f32 x, f32 y) {
	camera_object_t *cam  = scene_camera;
	f32              dist = camera_distance();
	transform_move(cam->base->transform, camera_object_look_world(cam), dist);
	transform_rotate(cam->base->transform, (vec4_t){0, 0, 1, 1.0}, x);
	transform_rotate(cam->base->transform, camera_object_right_world(cam), y);
	transform_move(cam->base->transform, camera_object_look_world(cam), -dist);
	g_context->ddirty = 2;
}

void viewport_orbit_opposite() {
	camera_object_t *cam  = scene_camera;
	vec4_t           look = camera_object_look(cam);
	f32              z    = math_abs(look.z) - 1.0;
	(z < 0.0001 && z > -0.0001) ? viewport_orbit(0, math_pi()) : viewport_orbit(math_pi(), 0);
}

void viewport_zoom(f32 f) {
	camera_object_t *cam = scene_camera;
	transform_move(cam->base->transform, camera_object_look(cam), f);
	g_context->ddirty = 2;
}

void viewport_update_camera_type(i32 camera_type) {
	camera_object_t *cam = scene_cameras->buffer[0];
	if (camera_type == CAMERA_TYPE_PERSPECTIVE) {
		cam->data->ortho = NULL;
	}
	else {
		f32_array_t *f32a = f32_array_create(4);
		f32          f    = cam->data->fov * vec4_len(mat4_get_loc(cam->base->transform->world)) / 2.5;
		f32a->buffer[0]   = -2 * f;
		f32a->buffer[1]   = 2 * f;
		f32a->buffer[2]   = -2 * f * (sys_h() / (float)sys_w());
		f32a->buffer[3]   = 2 * f * (sys_h() / (float)sys_w());
		cam->data->ortho  = f32a;
	}
	camera_object_build_proj(cam, -1.0);
	g_context->ddirty = 2;
}

void viewport_save_texture(gpu_texture_t *screenshot) {
	// Save into the textures tab
	if (g_project->packed_assets == NULL) {
		g_project->packed_assets = any_array_create_from_raw((void *[]){}, 0);
	}

	i32   num = 0;
	char *abs = "/packed/screenshot0.png";
	for (i32 i = 0; i < g_project->packed_assets->length; ++i) {
		packed_asset_t *pa = g_project->packed_assets->buffer[i];
		if (string_equals(pa->name, abs)) {
			i = 0;
			num++;
			abs = string("/packed/screenshot%d.png", num);
		}
	}
	packed_asset_t *pa = calloc(1, sizeof(packed_asset_t));
	pa->name           = abs;
	pa->bytes          = iron_encode_png(gpu_get_texture_pixels(screenshot), screenshot->width, screenshot->height, 0);
	any_array_push(g_project->packed_assets, pa);
	any_map_set(data_cached_textures, abs, screenshot);
	import_texture_run(abs, true);
}

void viewport_save_texture_to_file(gpu_texture_t *screenshot, char *path) {
	iron_write_png(path, gpu_get_texture_pixels(screenshot), screenshot->width, screenshot->height, 0);
}

void viewport_capture_screenshot() {
	render_target_t *rt  = any_map_get(render_path_render_targets, "last");
	gpu_texture_t   *tex = rt->_image;

	gpu_texture_t *screenshot = gpu_create_render_target(tex->width, tex->height, GPU_TEXTURE_FORMAT_RGBA32);
	draw_begin(screenshot, false, 0);
	draw_image(tex, 0, 0);
	draw_end();

	viewport_save_texture(screenshot);
	g_context->capturing_screenshot = false;
	g_context->ddirty               = 2;
}

void viewport_capture_screenshot_to(gpu_texture_t *target, float x, float y, float w, float h) {
	render_target_t *rt  = any_map_get(render_path_render_targets, "last");
	gpu_texture_t   *tex = rt->_image;

	// Crop the viewport texture to a square
	float size = tex->width < tex->height ? tex->width : tex->height;
	float sx   = (tex->width - size) / 2.0f;
	float sy   = (tex->height - size) / 2.0f;

	draw_begin(target, false, 0);
	draw_scaled_sub_image(tex, sx, sy, size, size, x, y, w, h);
	draw_end();

	g_context->capturing_screenshot = false;
	g_context->ddirty               = 2;
}

void viewport_capture_video_frame() {
	// The viewport was drawn into viewport_video_frame, copy it to the framebuffer
	gpu_framebuffer_redirect = NULL;
	gpu_texture_t *frame     = viewport_video_frame;
	i32            w         = viewport_video_w;
	i32            h         = viewport_video_h;
	i32            x         = math_min(sys_x(), frame->width - w);
	i32            y         = math_min(sys_y(), frame->height - h);
	draw_begin(NULL, false, 0);
	draw_set_pipeline(pipes_copy_fb);
	draw_scaled_sub_image(frame, x, y, w, h, x, y, w, h);
	draw_set_pipeline(NULL);
	draw_end();

	f64 time = iron_time();
	if (viewport_video_stepped) {
		if (viewport_video_time < 0.0) {
			return;
		}
		if (render_path_base_path_trace_converging()) {
			return;
		}
		time                = viewport_video_time;
		viewport_video_time = -1.0;
	}

	// Crop the viewport rect in place
	buffer_t *pixels = gpu_get_texture_pixels(frame);
	for (i32 i = 0; i < h; ++i) {
		memmove(pixels->buffer + i * w * 4, pixels->buffer + ((y + i) * frame->width + x) * 4, w * 4);
	}
	iron_mp4_encode(pixels, time);
}

void viewport_capture_video_draw() {
	// Recording time and stop button
	f32   scale = UI_SCALE();
	i32   t     = (i32)(iron_time() - viewport_video_start);
	char *time  = string_tmp("%02d:%02d", t / 60, t % 60);
	char *stop  = tr("Stop");
	draw_begin(NULL, false, 0);
	draw_set_font(g_font, g_ui->font_size);
	f32  pad   = 8 * scale;
	f32  h     = ui_header_h - 6 * scale;
	f32  r     = h / 5.0;
	f32  fh    = draw_font_height(draw_font, draw_font_size);
	f32  tw    = draw_string_width(draw_font, draw_font_size, "00:00");
	f32  bw    = draw_string_width(draw_font, draw_font_size, stop) + pad * 2;
	f32  w     = r * 2 + pad + tw + pad + bw;
	f32  x     = math_floor((iron_window_width() - w) / 2.0);
	f32  y     = math_floor((ui_header_h - h) / 2.0);
	f32  bx    = x + w - bw;
	bool hover = mouse_x >= bx && mouse_x < bx + bw && mouse_y >= y && mouse_y < y + h;
	draw_set_color(g_theme->WINDOW_BG_COL);
	draw_filled_rect(x - pad, y, w + pad, h);
	draw_set_color(0xffe53935);
	draw_filled_circle(x + r, y + h / 2.0, r, 16);
	draw_set_color(g_theme->TEXT_COL);
	draw_string(time, x + r * 2 + pad, y + (h - fh) / 2.0);
	draw_set_color(hover ? g_theme->HOVER_COL : g_theme->BUTTON_COL);
	draw_filled_rect(bx, y, bw, h);
	draw_set_color(g_theme->TEXT_COL);
	draw_string(stop, bx + pad, y + (h - fh) / 2.0);
	draw_end();

	if (hover && mouse_started("left")) {
		viewport_capture_video_end();
	}
}

void viewport_capture_video_begin() {
	if (string_equals(g_project->_->filepath, "")) {
		console_error(tr("Save project first"));
		return;
	}
	viewport_recording   = true;
	char *path           = string("%s/output.mp4", path_base_dir(g_project->_->filepath));
	viewport_video_w     = sys_w();
	viewport_video_h     = sys_h();
	viewport_video_start = iron_time();
	viewport_video_frame = gpu_create_render_target(iron_window_width(), iron_window_height(), GPU_TEXTURE_FORMAT_FRAMEBUFFER);

	// Keep post effects that change every frame out of the video
	viewport_video_vignette = g_config->rp_vignette;
	viewport_video_grain    = g_config->rp_grain;
	g_config->rp_vignette   = 0.0;
	g_config->rp_grain      = 0.0;
	g_context->ddirty       = 2;
	iron_mp4_begin(path, viewport_video_w, viewport_video_h);
}

void viewport_capture_video_end() {
	iron_mp4_end();
	gpu_delete_texture(viewport_video_frame);
	viewport_video_frame   = NULL;
	viewport_recording     = false;
	viewport_video_stepped = false;
	viewport_video_time    = -1.0;
	g_config->rp_vignette  = viewport_video_vignette;
	g_config->rp_grain     = viewport_video_grain;
	g_context->ddirty      = 2;
}
