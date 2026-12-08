#include "../base/tools/amake/amake.h"

project_t *main() {
	flags->name                = "Armory3D";
	flags->package             = "com.armory3d";
	flags->embed               = has_arg("--embed");
	flags->with_physics        = true;
	flags->with_nfd            = true;
	flags->with_eval           = true;
	flags->with_plugins        = true;
	flags->with_kong           = true;
	flags->with_raytrace       = true;
	flags->with_bc7            = true;
	flags->with_audio          = true;
	flags->idle_sleep          = flags->embed;
	flags->export_version_info = true;
	flags->export_data_list    = platform == PLATFORM_ANDROID; // .apk contents
	bool with_tcc              = true;                         // Compile scripts with libtcc
	bool with_mipmaps          = true;
	bool is_player             = false;
	bool is_editor             = true;

	if (platform == PLATFORM_WASM) {
		flags->with_nfd         = false;
		flags->with_plugins     = false;
		flags->export_data_list = true;
	}

	project_t *project = project_create(flags->name);
	add_project(project, "../base");
	add_cfiles(project, "../paint/sources/startup.c");
	add_cfiles(project, "../paint/sources/minic_api.c");
	add_cfiles(project, "../paint/sources/main.c");
	add_shaders(project, "../paint/shaders/*.shader");
	add_shader(project, "../paint/shaders/compute/dilate_index.shader", "dilate_index", "");
	add_shader(project, "../paint/shaders/compute/dilate.shader", "dilate_rgba32", "FORMAT_RGBA32");
	add_shader(project, "../paint/shaders/compute/dilate.shader", "dilate_rgba64", "FORMAT_RGBA64");
	add_shader(project, "../paint/shaders/compute/dilate_copy.shader", "dilate_copy_rgba32", "FORMAT_RGBA32");
	add_shader(project, "../paint/shaders/compute/dilate_copy.shader", "dilate_copy_rgba64", "FORMAT_RGBA64");
	add_shader(project, "../paint/shaders/compute/terrain.shader", "terrain_init", "_INIT");
	add_shader(project, "../paint/shaders/compute/terrain.shader", "terrain_fill", "_FILL");
	add_shader(project, "../paint/shaders/compute/terrain.shader", "terrain_flow", "_FLOW");
	add_shader(project, "../paint/shaders/compute/terrain.shader", "terrain_thermal", "_THERMAL");
	add_shader(project, "../paint/shaders/compute/terrain.shader", "terrain_pack", "_PACK");
	add_shader(project, "../paint/shaders/compute/sky.shader", "sky_transmittance", "_TRANSMITTANCE");
	add_shader(project, "../paint/shaders/compute/sky.shader", "sky_multiscatter", "_MULTISCATTER");
	add_shader(project, "../paint/shaders/compute/sky.shader", "sky_envmap", "_ENVMAP");
	add_assets(project, "../paint/assets/*", "data/{name}", 0);
	add_assets(project, "../paint/assets/export_presets/*", "data/export_presets/{name}", 0);
	add_assets(project, "../paint/assets/keymap_presets/*", "data/keymap_presets/{name}", 0);
	add_assets(project, "../paint/assets/licenses/**", "data/licenses/{name}", 0);
	add_assets(project, "../paint/assets/plugins/*", "data/plugins/{name}", 0);
	add_assets(project, "../paint/assets/meshes/*", "data/meshes/{name}", ASSET_NOEMBED);
	add_assets(project, "../paint/assets/meshes/default/*", "data/meshes/{name}", 0); // Embed default mesh
	add_assets(project, "../paint/assets/locale/*", "data/locale/{name}", 0);
	add_assets(project, "../paint/assets/readme/readme.txt", "{name}", 0);
	if (with_tcc) {
		add_define(project, "WITH_TCC");
		if (!fs_exists("build/tinycc/libtcc.c")) {
			os_popen(string("unzip -qo %s/../base/tools/tcc/src.zip -d %s/build", flags->dirname, flags->dirname));
			fs_writefile("build/tinycc/config.h", "#define TCC_VERSION \"0.9.28rc\"\n#define CONFIG_TCC_PREDEFS 1\n");
			fs_writefile("build/tinycc/tccdefs_.h", "\"\"\n");
		}
		add_include_dir(project, "build/tinycc");
		add_cfiles(project, "build/tinycc/libtcc.c");
	}
	if (!flags->embed) {
		add_assets(project, "../base/assets/extra/*", "data/{name}", 0); // font_cjk.ttc
	}
	if (with_mipmaps) {
		add_define(project, "WITH_MIPMAPS");
	}
	if (is_player) {
		add_define(project, "IS_PLAYER");
	}
	if (is_editor) {
		add_define(project, "IS_EDITOR");
		add_include_dir(project, "../paint/sources");
		add_cfiles(project, "sources/*.c");
	}
	
	if (flags->with_plugins) {
		project_t *plugins = add_project(project, "../paint/plugins");
		if (plugins != NULL) {
			project_flatten(plugins);
		}
	}

	return project;
}
