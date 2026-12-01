// ../../make --run

#include <iron_physics.h>
#include "camera.c"
#include <iron.h>

physics_body_t *body;

void render_commands() {
	render_path_set_target("", NULL, NULL, GPU_CLEAR_COLOR | GPU_CLEAR_DEPTH, 0xff6495ed, 1.0);
	_mesh_object_last_pipeline = NULL;
	for (i32 i = 0; i < scene_meshes->length; ++i) {
		mesh_object_t *mesh = scene_meshes->buffer[i];
		mesh_object_render(mesh, mesh->material->contexts->buffer[0], _render_path_bind_params);
	}
	render_path_end();
}

void scene_update(void *_) {
	physics_world_update();
	camera_update();

	if (keyboard_started("space")) {
		transform_t *t = body->obj->transform;
		t->loc         = (vec4_t){0, 0, 5, 1.0};
		t->rot         = (quat_t){0, 0, 0, 1};
		physics_body_sync_transform(body);
	}
}

void scene_ready() {
	// Set camera
	transform_t *t = scene_camera->base->transform;
	t->loc         = (vec4_t){0, -10, 0, 1.0};
	t->rot         = quat_from_to((vec4_t){0, 0, 1, 1.0}, (vec4_t){0, -1, 0, 1.0});
	transform_build_matrix(t);

	sys_notify_on_update(scene_update, NULL);

	object_t *cube = scene_get_child("Cube");

	physics_world_create();

	object_t *sphere       = scene_get_child("Sphere");
	sphere->transform->loc = (vec4_t){0, 0, 5, 1.0};
	transform_build_matrix(sphere->transform);
	body = physics_body_create(sphere, PHYSICS_SHAPE_SPHERE, 1);

	physics_body_create(cube, PHYSICS_SHAPE_MESH, 1);
}

void ready() {
	render_path_commands    = render_commands;
	object_desc_t *cube_obj = calloc(1, sizeof(object_desc_t));
	cube_obj->name          = "Cube";
	cube_obj->type          = "mesh_object";
	cube_obj->data_ref      = "cube.arm/Cube";
	cube_obj->material_ref  = "MyShader";
	cube_obj->visible       = true;
	cube_obj->spawn         = true;

	object_desc_t *sphere_obj = calloc(1, sizeof(object_desc_t));
	sphere_obj->name          = "Sphere";
	sphere_obj->type          = "mesh_object";
	sphere_obj->data_ref      = "sphere.arm/Sphere";
	sphere_obj->material_ref  = "MyShader";
	sphere_obj->visible       = true;
	sphere_obj->spawn         = true;

	object_desc_t *cam_obj = calloc(1, sizeof(object_desc_t));
	cam_obj->name          = "Camera";
	cam_obj->type          = "camera_object";
	cam_obj->data_ref      = "MyCamera";
	cam_obj->visible       = true;
	cam_obj->spawn         = true;

	camera_data_t *cam_data = calloc(1, sizeof(camera_data_t));
	cam_data->name          = "MyCamera";
	cam_data->near_plane    = 0.1;
	cam_data->far_plane     = 100.0;
	cam_data->fov           = 0.85;

	world_data_t *world_data = calloc(1, sizeof(world_data_t));
	world_data->name         = "MyWorld";
	world_data->color        = 0xff000000;

	shader_context_t *scon = calloc(1, sizeof(shader_context_t));
	scon->name             = "mesh";
	scon->vertex_shader    = "mesh.vert";
	scon->fragment_shader  = "mesh.frag";
	scon->compare_mode     = "less";
	scon->cull_mode        = "clockwise";
	scon->depth_write      = true;
	scon->vertex_elements  = any_array_create_from_raw(
	    (void *[]){
	        vertex_element_create("pos", "short4norm"),
	        vertex_element_create("nor", "short2norm"),
	        vertex_element_create("tex", "short2norm"),
	    },
	    3);
	scon->constants         = any_array_create_from_raw((void *[]){shader_const_create("WVP", "float4x4", "_world_view_proj_matrix")}, 1);
	scon->texture_units     = any_array_create_from_raw((void *[]){tex_unit_create("my_texture", NULL)}, 1);
	scon->bind_textures     = any_array_create_from_raw((void *[]){bind_tex_create("my_texture", "texture.k")}, 1);
	scon->color_attachments = any_array_create_from_raw((void *[]){"FB"}, 1);
	scon->depth_attachment  = "D32";

	shader_data_t *sdata = calloc(1, sizeof(shader_data_t));
	sdata->name          = "MyShader";
	sdata->contexts      = any_array_create_from_raw((void *[]){scon}, 1);

	scene_t *scene      = calloc(1, sizeof(scene_t));
	scene->name         = "Scene";
	scene->objects      = any_array_create_from_raw((void *[]){cube_obj, sphere_obj, cam_obj}, 3);
	scene->camera_datas = any_array_create_from_raw((void *[]){cam_data}, 1);
	scene->camera_ref   = "Camera";
	scene->world_ref    = "MyWorld";
	scene->world_datas  = any_array_create_from_raw((void *[]){world_data}, 1);
	scene->shader_datas = any_array_create_from_raw((void *[]){sdata}, 1);

	data_cached_scene_raws = any_map_create();
	any_map_set(data_cached_scene_raws, scene->name, scene);

	// Instantiate scene
	scene_create(scene);
	scene_ready();
}

void _kickstart() {
	iron_window_options_t *ops = calloc(1, sizeof(iron_window_options_t));
	ops->title                 = "Empty";
	ops->width                 = 1280;
	ops->height                = 720;
	ops->x                     = -1;
	ops->y                     = -1;
	ops->features              = IRON_WINDOW_FEATURES_RESIZABLE | IRON_WINDOW_FEATURES_MINIMIZABLE | IRON_WINDOW_FEATURES_MAXIMIZABLE;
	ops->mode                  = IRON_WINDOW_MODE_WINDOW;
	ops->frequency             = 60;
	ops->vsync                 = true;
	ops->depth_bits            = 32;
	sys_start(ops);
	ready();
	iron_start();
}

////

any_map_t *ui_children;
any_map_t *ui_nodes_custom_buttons;
i32        pipes_offset;
char      *strings_check_internet_connection() {
	return "";
}
void  console_error(char *s) {}
void  console_info(char *s) {}
char *tr(char *id) {
	return id;
}
i32 pipes_get_constant_location(char *s) {
	return 0;
}
