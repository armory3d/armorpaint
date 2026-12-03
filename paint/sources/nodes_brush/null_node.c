
#include "../global.h"

typedef struct null_node {
	struct logic_node *base;
} null_node_t;

logic_node_value_t *null_node_get(null_node_t *self, i32 from) {
	return NULL;
}

void *null_node_create(ui_node_t *raw, f32_array_t *args) {
	null_node_t *n = calloc(1, sizeof(null_node_t));
	n->base        = logic_node_create(n);
	n->base->get   = float_node_get;
	return n;
}

void null_node_init() {}
