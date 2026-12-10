
#pragma once

#include "enums.h"
#include "types.h"
#include <iron.h>

char *manifest_title           = MANIFEST_TITLE;
char *manifest_version         = "1.2alpha";
char *manifest_version_project = "25";
char *manifest_version_config  = "6";
char *manifest_url             = "https://armorpaint.org";
char *manifest_url_android     = "https://play.google.com/store/apps/details?id=org.armorpaint";
char *manifest_url_ios         = "https://apps.apple.com/app/armorpaint/id1533967534";

context_t   *g_context;
project_t   *g_project;
config_t    *g_config;
void (*config_on_create_default)(config_t *) = NULL;
any_map_t   *g_keymap;
ui_t        *g_ui;
draw_font_t *g_font;
ui_theme_t  *g_theme;
any_map_t   *g_plugins;

any_map_t       *ui_nodes_custom_buttons;
gpu_texture_t   *lut_image             = NULL;
i32              lut_size              = 0;
gpu_texture_t   *layers_temp_image     = NULL;
gpu_texture_t   *layers_expa           = NULL;
gpu_texture_t   *layers_expb           = NULL;
gpu_texture_t   *layers_expc           = NULL;
f32              layers_default_base   = 0.5;
bool             layers_crop           = false;
i32              layers_crop_x         = 0;
i32              layers_crop_y         = 0;
f32              layers_default_rough  = 0.4;
ui_align_t       config_button_align   = UI_ALIGN_LEFT;
char            *config_button_spacing = "       ";
i32              box_export_tab;
string_array_t  *box_export_files = NULL;
i32              box_export_mesh;
i32              box_export_preset_index;
export_preset_t *box_export_preset = NULL;
string_array_t  *box_export_channels;
string_array_t  *box_export_color_spaces;
i32              box_export_player_target;
gpu_pipeline_t  *pipes_copy;
gpu_pipeline_t  *pipes_copy_fb;
gpu_pipeline_t  *pipes_copy8;
gpu_pipeline_t  *pipes_copy64;
gpu_pipeline_t  *pipes_copy128;
gpu_pipeline_t  *pipes_copy_bgra;
gpu_pipeline_t  *pipes_copy_rgb = NULL;
gpu_pipeline_t  *pipes_merge_mask;
gpu_pipeline_t  *pipes_invert_mask;
gpu_pipeline_t  *pipes_apply_mask;
gpu_pipeline_t  *pipes_colorid_to_mask;
i32              pipes_tex0;
i32              pipes_tex1;
i32              pipes_texmask;
i32              pipes_texa;
i32              pipes_opac;
i32              pipes_blending;
i32              pipes_tex1w;
i32              pipes_tex0_mask;
i32              pipes_texa_mask;
i32              pipes_opac_apply_mask;
i32              pipes_tex0_merge_mask;
i32              pipes_texa_merge_mask;
i32              pipes_tex_colorid;
i32              pipes_texpaint_colorid;
i32              pipes_opac_merge_mask;
i32              pipes_blending_merge_mask;
gpu_texture_t   *pipes_temp_mask_image = NULL;
gpu_pipeline_t  *pipes_cursor;
i32              pipes_cursor_vp;
i32              pipes_cursor_inv_vp;
i32              pipes_cursor_mouse;
i32              pipes_cursor_tex_step;
i32              pipes_cursor_radius;
i32              pipes_cursor_camera_right;
i32              pipes_cursor_tint;
i32              pipes_cursor_camera_up;
i32              pipes_cursor_camera_align;
i32              pipes_cursor_gbufferd;
gpu_pipeline_t  *pipes_cursor_decal;
i32              pipes_cursor_decal_vp;
i32              pipes_cursor_decal_inv_vp;
i32              pipes_cursor_decal_mouse;
i32              pipes_cursor_decal_tex_step;
i32              pipes_cursor_decal_radius;
i32              pipes_cursor_decal_camera_right;
i32              pipes_cursor_decal_opacity;
i32              pipes_cursor_decal_angle;
i32              pipes_cursor_decal_scale_x;
i32              pipes_cursor_decal_camera_up;
i32              pipes_cursor_decal_camera_align;
i32              pipes_cursor_decal_gbufferd;
i32              pipes_cursor_decal_texdecal;
i32              pipes_cursor_decal_gbuffer0;
gpu_pipeline_t  *pipes_cursor_2d;
gpu_pipeline_t  *pipes_cursor_2d_fb;
i32              pipes_cursor_2d_center;
i32              pipes_cursor_2d_size;
i32              pipes_cursor_2d_radius;
i32              pipes_cursor_2d_width;
gpu_pipeline_t  *pipes_outline;
i32              pipes_outline_color;
i32              pipes_outline_tex_step;
i32              pipes_outline_tex;
i32              pipes_offset;
any_map_t       *import_texture_importers;
any_map_t       *import_text_importers;

#ifdef IRON_WINDOWS
char *ui_files_default_path = "C:\\Users";
#elif defined(IRON_MACOS)
char *ui_files_default_path = "/Users";
#else
char *ui_files_default_path = "/";
#endif

char            *ui_files_filename;
char            *ui_files_path;
char            *ui_files_last_path     = "";
bool             base_ui_enabled        = true;
bool             base_view3d_show       = true;
i32              base_appx              = 0;
i32              base_appy              = 0;
bool             base_is_dragging       = false;
bool             base_is_resizing       = false;
bool             base_workspace_pending = false;
i32              base_workspace_preset  = WORKSPACE_PRESET_NONE;
asset_t         *base_drag_asset        = NULL;
swatch_color_t  *base_drag_swatch       = NULL;
char            *base_drag_file         = NULL;
gpu_texture_t   *base_drag_file_icon    = NULL;
f32              base_drag_off_x        = 0.0;
f32              base_drag_off_y        = 0.0;
i32              base_default_element_w = 100;
i32              base_default_element_h = 28;
i32              base_default_font_size = 13;
i32              base_res;
f32              base_res_x;
f32              base_res_y;
i32              base_bits;
string_array_t  *base_drop_paths;
slot_material_t *base_drag_material = NULL;
slot_layer_t    *base_drag_layer    = NULL;
slot_brush_t    *base_drag_brush    = NULL;
slot_font_t     *base_drag_font     = NULL;
slot_sound_t    *base_drag_sound    = NULL;
mesh_object_t   *base_drag_mesh     = NULL;
bool             base_player        = false;
bool             base_player_lock   = false;

bool                    ui_base_show = true;
i32                     ui_base_viewport_col;
i32                     ui_toolbar_default_w = 36;
ui_window_t            *ui_toolbar_handle;
ui_window_t            *ui_toolbar_split_handle;
string_array_t         *ui_toolbar_tool_names;
f32                     ops_path_tool_radius      = 0.03;
f32                     ops_text_tool_size        = 0.5;
f32                     ops_text_tool_depth       = 0.1;
f32                     ops_shape_tool_segments[] = {0, 1, 0, 128, 64, 64, 32, 64}; // From TOOL_TYPE_EMPTY to TOOL_TYPE_TORUS
i32                     ops_sculpt_tool_mode      = 0;                              // 0 = Quad, 1 = Triangle
string_array_t         *ui_toolbar_tooltip_extras;
mat4_t                  uniforms_ext_ortho_p;
i32                     box_projects_tab_index;
char                   *box_projects_search = "";
history_step_t_array_t *history_steps;
i32                     history_undo_i      = 0;     // Undo layer
i32                     history_undos       = 0;     // Undos available
i32                     history_redos       = 0;     // Redos available
bool                    history_push_undo   = false; // Store undo on next paint
slot_layer_t_array_t   *history_undo_layers = NULL;
char                   *tab_scripts_text    = "";
i32                     tab_scripts_line; // Active line of the script text area
bool                    tab_scripts_minimap_dirty = true;
bool                    tab_swatches_pbr          = false;
extern int              tab_stages_selected;
extern bool             tab_timeline_playing;
extern i32              tab_timeline_selected_frame;
any_map_t              *import_mesh_importers;
i32                     ui_menubar_default_w = 395;
ui_window_t            *ui_menubar_hwnd;
ui_window_t            *ui_menubar_split_hwnd;
ui_window_t            *ui_menubar_menu_handle;
i32                     ui_menubar_w;
any_map_t              *translator_translations;
bool                    ui_menu_show                         = false;
bool                    ui_menu_nested                       = false;
i32                     ui_menu_x                            = 0;
i32                     ui_menu_y                            = 0;
i32                     ui_menu_h                            = 0;
bool                    ui_menu_keep_open                    = false;
void (*ui_menu_commands)(void)                               = NULL;
bool                      ui_menu_show_first                 = true;
i32                       render_path_base_bloom_current_mip = 0;
f32                       render_path_base_bloom_sample_scale;
bool                      render_path_base_buf_swapped = false;
string_array_t           *project_default_mesh_list    = NULL;
gpu_pipeline_t           *ui_view2d_pipe;
i32                       ui_view2d_channel_loc;
view_2d_type_t            ui_view2d_type = VIEW_2D_TYPE_LAYER;
bool                      ui_view2d_show = false;
i32                       ui_view2d_wx;
i32                       ui_view2d_wy;
i32                       ui_view2d_ww;
i32                       ui_view2d_wh;
ui_window_t              *ui_view2d_hwnd;
f32                       ui_view2d_pan_x            = 0.0;
f32                       ui_view2d_pan_y            = 0.0;
f32                       ui_view2d_pan_scale        = 1.0;
bool                      ui_view2d_tiled_show       = false;
sound_t                  *ui_view2d_sound_playing    = NULL;
bool                      player_running             = false;
bool                      player_in_editor           = false;
bool                      viewport_recording         = false;
gpu_texture_t            *viewport_video_frame       = NULL;
i32                       viewport_video_w           = 0;
i32                       viewport_video_h           = 0;
f64                       viewport_video_start       = 0.0;
bool                      viewport_video_stepped     = false; // Frames are encoded only when viewport_video_time is set
f64                       viewport_video_time        = -1.0;
f32                       viewport_video_vignette    = 0.0;
f32                       viewport_video_grain       = 0.0;
bool                      node_shader_dump_to_script = false;
node_shader_context_t    *parser_material_con;
node_shader_t            *parser_material_kong;
string_array_t           *parser_material_parsed;
ui_node_t_array_t        *parser_material_parents;
ui_node_canvas_t_array_t *parser_material_canvases;
ui_node_t_array_t        *parser_material_nodes;
ui_node_link_t_array_t   *parser_material_links;
f32                       parser_material_eps = 0.000001;
any_map_t                *parser_material_node_values;
any_map_t                *parser_material_node_vectors;
any_map_t                *parser_material_custom_nodes;
bool                      parser_material_parse_height       = false;
bool                      parser_material_parse_emission     = false;
bool                      parser_material_parse_subsurface   = false;
bool                      parser_material_parsing_basecolor  = false;
bool                      parser_material_triplanar          = false; // Sample using tex_coord/1/2 & tex_coord_blend
bool                      parser_material_sample_keep_aspect = false; // Adjust uvs to preserve texture aspect ratio
#ifdef WITH_MIPMAPS
bool parser_material_straight_cutouts = false;
#endif
char                 *parser_material_sample_uv_scale       = "1.0";
bool                  parser_material_transform_color_space = true;
bool                  parser_material_blur_passthrough      = false;
bool                  parser_material_warp_passthrough      = false;
bool                  parser_material_terrain_passthrough   = false;
bool                  parser_material_atlas_uv              = false; // tex_coord_atlas holds the udim atlas uv
ui_node_canvas_t     *parser_material_start_group           = NULL;
ui_node_t_array_t    *parser_material_start_parents         = NULL;
ui_node_t            *parser_material_start_node            = NULL;
char                 *parser_material_out_normaltan; // Raw tangent space normal parsed from normal map
any_map_t            *parser_material_script_links     = NULL;
bool                  project_scripts_trusted          = true;
bool                  import_arm_keep_script_trust     = false;
bool                  parser_material_is_frag          = true;
#ifdef IS_PLAYER
bool args_player = true;
#else
bool args_player = false;
#endif
bool                  args_background                  = false;
bool                  agent_running                    = false;
i32                   ops_render_material_preview_size = 256;
f32                   ops_render_brush_wave_strip      = 0.25; // Wave preview height relative to its width
i32                   ops_render_node_preview_size     = 512;
i32                   ops_render_decal_preview_size    = 512;
i32                   ops_render_layer_preview_size    = 200;
i32                   ops_render_font_preview_size     = 200;
char                 *ops_render_default_envmap_name   = "World_default";
i32                   ops_render_default_envmap_w      = 512;
char                 *tab_browser_path                 = "";
char                 *tab_browser_search               = "";
bool                  tab_browser_refresh              = false;
extern i32            ui_files_selected;
extern i32            path_point_dragging;
extern i32            path_layer_last_active;
extern float          ops_uv_unwrap_margin;
extern int            ops_uv_unwrap_rotation;
extern float          ops_uv_unwrap_angle;
i32                   ui_header_default_h = 30;
i32                   ui_header_h;
ui_window_t          *ui_header_handle;
ui_window_t          *ui_header_split_handle;
any_map_t            *parser_logic_custom_nodes;
any_map_t            *resource_bundled;
i32                   render_path_raytrace_bake_rays_pix       = 0;
i32                   render_path_raytrace_bake_rays_sec       = 0;
i32                   render_path_raytrace_bake_current_sample = 0;
bool                  bake_texture_node_baking                 = false;
gpu_texture_t        *bake_texture_node_texpaint               = NULL;
shader_context_t     *make_material_paint_scon                 = NULL; // Texture space paint pass
shader_context_t     *make_material_depth_scon                 = NULL;
any_array_t          *make_material_mesh_scons                 = NULL; // shader_context_t[], one per mesh layer pass
bool                  make_material_height_used                = false;
bool                  make_material_emis_used                  = false;
bool                  make_material_subs_used                  = false;
bool                  ui_nodes_show                            = false;
i32                   ui_nodes_wx;
i32                   ui_nodes_wy;
i32                   ui_nodes_ww;
i32                   ui_nodes_wh;
canvas_type_t         ui_nodes_canvas_type       = CANVAS_TYPE_MATERIAL;
bool                  ui_nodes_grid_redraw       = true;
i32                   ui_nodes_grid_cell_w       = 200;
i32                   ui_nodes_grid_small_cell_w = 40;
ui_window_t          *ui_nodes_hwnd;
node_group_t_array_t *ui_nodes_group_stack;
f32                   ui_nodes_last_zoom = 1.0;
i32                   _ui_nodes_type; // Group socket edit box
char                 *_ui_nodes_name = "";
f32                   _ui_nodes_min;
f32                   _ui_nodes_max;
f32                   _ui_nodes_vals[4];
ui_node_t_array_t    *nodes_brush_category0;
string_array_t       *nodes_brush_categories;
node_list_t_array_t  *nodes_brush_list;
any_map_t            *nodes_brush_creates;
string_array_t       *nodes_material_categories;
ui_node_t_array_t    *nodes_material_input;
ui_node_t_array_t    *nodes_material_texture;
ui_node_t_array_t    *nodes_material_color;
ui_node_t_array_t    *nodes_material_utilities;
ui_node_t_array_t    *nodes_material_neural;
ui_node_t_array_t    *nodes_material_group;
node_list_t_array_t  *nodes_material_list   = NULL;
string_array_t       *nodes_mesh_categories = NULL;
ui_node_t_array_t    *nodes_mesh_input;
ui_node_t_array_t    *nodes_mesh_modifier;
ui_node_t_array_t    *nodes_mesh_combine;
ui_node_t_array_t    *nodes_mesh_utilities;
ui_node_t_array_t    *nodes_mesh_group;
ui_node_t            *nodes_mesh_group_def;
node_list_t_array_t  *nodes_mesh_list = NULL;
ui_node_t            *nodes_mesh_input_def;
ui_node_t            *nodes_mesh_output_def;
any_map_t            *nodes_mesh_node_evals;
any_map_t            *nodes_mesh_node_vectors;
i32                   context_deselected_uid = -1; // Paint object with no outline and gizmo in the viewport
any_array_t          *nodes_mesh_slots;
i32                   nodes_mesh_eval_depth;
ui_node_canvas_t     *nodes_mesh_eval_canvas;
mesh_nodes_t         *nodes_mesh_eval_slot;
mesh_object_t        *nodes_mesh_eval_object;
bool                  nodes_mesh_eval_unwrap;
i32                   nodes_mesh_vector_socket; // Output socket of the node evaluated by nodes_mesh_vector
i32                   nodes_mesh_eval_socket;
u32                   nodes_mesh_eval_group_key = 0;
bool                  nodes_mesh_script_running = false;
bool                  nodes_mesh_eval_reads_frame;
i32                   make_mesh_layer_pass_count = 1;

i32             ui_sidebar_default_w_mini  = 56;
i32             ui_sidebar_default_w_full  = 280;
i32             ui_sidebar_default_w_large = 295;
i32             ui_sidebar_default_w;
ui_window_t    *ui_sidebar_hminimized;
i32             ui_sidebar_w_mini;
char           *console_message       = "";
f32             console_message_timer = 0.0;
i32             console_message_color = 0x00000000;
string_array_t *console_last_traces;
char           *console_capture = NULL;
vec4_t          camera_origins[2];
mat4_t          camera_views[2];
i32             box_preferences_tab;
string_array_t *box_preferences_files_plugin        = NULL;
slot_layer_t   *render_path_paint_live_layer        = NULL;
i32             render_path_paint_live_layer_drawn  = 0;
bool            render_path_paint_live_layer_locked = false;
bool            render_path_paint_push_undo_last;
bool            render_path_paint_baking    = false;
bool            render_path_paint_fill_pick = false;
bool            ui_box_show                 = false;
ui_window_t    *ui_box_hwnd;
bool            ui_box_click_to_hide  = true;
i32             ui_box_modalw         = 400;
i32             ui_box_modalh         = 170;
char           *tab_layers_layer_name = "";
char           *tab_meshes_mesh_name  = "";
slot_layer_t   *tab_layers_l;
paint_tex_t     tab_layers_preview_tex           = PAINT_TEX_BASE;
gpu_texture_t  *ops_uv_uvmap                     = NULL;
bool            ops_uv_uvmap_cached              = false;
gpu_texture_t  *ops_uv_trianglemap               = NULL;
bool            ops_uv_trianglemap_cached        = false;
gpu_texture_t  *ops_uv_dilatemap                 = NULL;
bool            ops_uv_dilatemap_cached          = false;
i32             ops_uv_dilatemap_version         = 0;
gpu_texture_t  *ops_uv_uvislandmap               = NULL;
bool            ops_uv_uvislandmap_cached        = false;
bool            ops_uv_seammap_cached            = false;
bool            ops_mesh_merged_stale            = false;
i32             render_path_raytrace_frame       = 0;
bool            render_path_raytrace_ready       = false;
bool            render_path_raytrace_init_shader = true;
f32_array_t    *render_path_raytrace_f32a;
mat4_t          render_path_raytrace_help_mat;
gpu_texture_t  *render_path_raytrace_last_envmap   = NULL;
bool            render_path_raytrace_is_bake       = false;
bool            render_path_raytrace_override_pass = false;
bool            render_path_raytrace_moving        = false;
f32             render_path_raytrace_fog_density   = 0.0;
u32             render_path_raytrace_fog_color     = 0xffffffff;
f32             render_path_raytrace_dof           = 0.0;
f32             render_path_raytrace_focus         = 0.0; // Depth of field focus distance, 0 = no focus
bool            render_path_raytrace_focus_lock    = false;
bool            render_path_raytrace_focus_pick    = false;

bool sculpt_push_undo       = false;
i32  ui_statusbar_default_h = 33;

any_imap_t                  *neural_node_results;
ui_node_t                   *neural_node_current;
i32                          neural_node_downloading = 0;
neural_node_model_t_array_t *neural_node_models      = NULL;

char *account_token = NULL; // NULL when signed out
char *account_email = NULL; // NULL until /auth/me answers
char *account_code  = NULL; // Shown while signing in, "" until the server hands one out

#if defined(IRON_METAL)
char *render_path_raytrace_ext = ".metal";
#elif defined(IRON_WEBGPU)
char *render_path_raytrace_ext = ".wgsl";
#else
char *render_path_raytrace_ext = ".spirv";
#endif

char *str_hue_sat = "\
float3 hsv_to_rgb(float3 c) { \
	float4 K = float4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0); \
	float3 p = abs(frac(c.xxx + K.xyz) * 6.0 - K.www); \
	return lerp(K.xxx, clamp(p - K.xxx, float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0)), c.y) * c.z; \
} \
float3 rgb_to_hsv(float3 c) { \
	float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0); \
	float4 p = lerp(float4(c.bg, K.wz), float4(c.gb, K.xy), step(c.b, c.g)); \
	float4 q = lerp(float4(p.xyw, c.r), float4(c.r, p.yzx), step(p.x, c.r)); \
	float d = q.x - min(q.w, q.y); \
	float e = 0.0000000001; \
	return float3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x); \
} \
float3 hue_sat(float3 col, float4 shift) { \
	float3 hsv = rgb_to_hsv(col); \
	hsv.x += shift.x; \
	hsv.y *= shift.y; \
	hsv.z *= shift.z; \
	return lerp(hsv_to_rgb(hsv), col, shift.w); \
} \
";

char *str_brightcontrast = "\
float3 brightcontrast(float3 col, float bright, float contr) { \
	float a = 1.0 + contr; \
	float b = bright - contr * 0.5; \
	return max(a * col + b, float3(0.0, 0.0, 0.0)); \
} \
";

char *str_cotangent_frame = "\
float3x3 cotangent_frame(float3 n, float3 p, float2 tex_coord) { \
	float2 duv1 = ddx(tex_coord); \
	float2 duv2 = ddy(tex_coord); \
	float3 dp1 = ddx(p); \
	float3 dp2 = ddy(p); \
	float3 dp2perp = cross(dp2, n); \
	float3 dp1perp = cross(n, dp1); \
	float3 t = dp2perp * duv1.x + dp1perp * duv2.x; \
	float3 b = dp2perp * duv1.y + dp1perp * duv2.y; \
	float invmax = rsqrt(max(dot(t, t), dot(b, b))); \
	return float3x3(t * invmax, b * invmax, n); \
} \
";

// let str_octahedron_wrap: string = "\
// float2 octahedron_wrap(float2 v) { \
// 	return (1.0 - abs(v.yx)) * (float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0)); \
// } \
// ";

char *str_octahedron_wrap = "\
float2 octahedron_wrap(float2 v) { \
	float2 a; \
	if (v.x >= 0.0) { a.x = 1.0; } else { a.x = -1.0; } \
	if (v.y >= 0.0) { a.y = 1.0; } else { a.y = -1.0; } \
	float2 r; \
	r.x = abs(v.y); \
	r.y = abs(v.x); \
	r.x = 1.0 - r.x; \
	r.y = 1.0 - r.y; \
	return r * a; \
} \
";

// let str_pack_float_int16: string = "\
// float pack_f32_i16(float f, uint i) { \
// 	float prec = float(1 << 16); \
// 	float maxi = float(1 << 4); \
// 	float prec_minus_one = prec - 1.0; \
// 	float t1 = ((prec / maxi) - 1.0) / prec_minus_one; \
// 	float t2 = (prec / maxi) / prec_minus_one; \
// 	return t1 * f + t2 * float(i); \
// } \
// ";

char *str_pack_float_int16 = "\
float pack_f32_i16(float f, uint i) { \
	return 0.062485207147583624 * min(f, 0.9990234375) + 0.062500476102698687 * float(i); \
} \
";

char *str_dither_bayer = "\
float dither_bayer(float2 uv) { \
	int x = int(uv.x % 4.0); \
	int y = int(uv.y % 4.0); \
	if (y == 0) { \
		if (x == 0) { \
			return 0.0 / 16.0; \
		} \
		if (x == 1) { \
			return 8.0 / 16.0; \
		} \
		if (x == 2) { \
			return 2.0 / 16.0; \
		} \
		return 10.0 / 16.0; \
	} \
	if (y == 1) { \
		if (x == 0) { \
			return 12.0 / 16.0; \
		} \
		if (x == 1) { \
			return 4.0 / 16.0; \
		} \
		if (x == 2) { \
			return 14.0 / 16.0; \
		} \
		return 6.0 / 16.0; \
	} \
	if (y == 2) { \
		if (x == 0) { \
			return 3.0 / 16.0; \
		} \
		if (x == 1) { \
			return 11.0 / 16.0; \
		} \
		if (x == 2) { \
			return 1.0 / 16.0; \
		} \
		return 9.0 / 16.0; \
	} \
	if (x == 0) { \
		return 15.0 / 16.0; \
	} \
	if (x == 1) { \
		return 7.0 / 16.0; \
	} \
	if (x == 2) { \
		return 13.0 / 16.0; \
	} \
	return 5.0 / 16.0; \
} \
";
