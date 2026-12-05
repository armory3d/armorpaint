// ArmorPad code editor
// ../../make --run

#include "../amake/amake.h"

project_t *main() {
	flags->name       = "ArmorPad";
	flags->package    = "org.armorpad";
	flags->embed      = has_arg("--embed");
	flags->idle_sleep = true;

	project_t *project = project_create(flags->name);
	add_project(project, "../../");
	add_cfiles(project, "sources/main.c");
	return project;
}
