
#include "../global.h"

static any_imap_t *meta_objects = NULL; // Object uid to meta_t, mesh_object_t is an engine type

static meta_t *meta_create() {
	return calloc(1, sizeof(meta_t));
}

static i32_array_t *meta_copy_i32(i32_array_t *a) {
	return a != NULL && a->length > 0 ? i32_array_create_from_array(a) : NULL;
}

meta_t *meta_copy(meta_t *m) {
	meta_t *c = meta_create();
	if (m == NULL) {
		return c;
	}
	if (m->tags != NULL && m->tags->length > 0) {
		c->tags = string_array_create(0);
		for (i32 i = 0; i < m->tags->length; ++i) {
			string_array_push(c->tags, string_copy(m->tags->buffer[i]));
		}
	}
	c->i32_keys   = meta_copy_i32(m->i32_keys);
	c->i32_values = meta_copy_i32(m->i32_values);
	return c;
}

// Never for a meta decoded from a file, it points into the file blob
void meta_free(meta_t *m) {
	if (m == NULL) {
		return;
	}
	for (i32 i = 0; m->tags != NULL && i < m->tags->length; ++i) {
		free(m->tags->buffer[i]);
	}
	array_delete(m->tags);
	array_delete(m->i32_keys);
	array_delete(m->i32_values);
	free(m);
}

bool meta_is_empty(meta_t *m) {
	return m == NULL || ((m->tags == NULL || m->tags->length == 0) && (m->i32_keys == NULL || m->i32_keys->length == 0));
}

meta_t *meta_copy_or_null(meta_t *m) {
	return meta_is_empty(m) ? NULL : meta_copy(m);
}

meta_t *meta_object(mesh_object_t *o) {
	return meta_objects != NULL ? any_imap_get(meta_objects, o->base->uid) : NULL;
}

// Takes ownership of m, frees the metadata the object had
void meta_object_set(mesh_object_t *o, meta_t *m) {
	meta_t *old = meta_object(o);
	if (old == m) {
		return;
	}
	meta_free(old);
	if (m == NULL) {
		if (old != NULL) {
			imap_delete(meta_objects, o->base->uid);
		}
		return;
	}
	if (meta_objects == NULL) {
		meta_objects = any_imap_create();
	}
	any_imap_set(meta_objects, o->base->uid, m);
}

void meta_objects_reset() {
	if (meta_objects == NULL) {
		return;
	}
	for (i32 i = 0; i < meta_objects->values->length; ++i) {
		meta_free(meta_objects->values->buffer[i]);
	}
	array_delete(meta_objects->keys);
	array_delete(meta_objects->values);
	free(meta_objects);
	meta_objects = NULL;
}

i32 meta_count(meta_category_t category) {
	any_array_t *items = meta_category_items(category);
	return items != NULL ? items->length : 0;
}

static meta_t **meta_slot(meta_category_t category, i32 index) {
	if (index < 0 || index >= meta_count(category)) {
		return NULL;
	}
	switch (category) {
	case META_CATEGORY_TEXTURE:
		return &g_project->_->assets->buffer[index]->meta;
	case META_CATEGORY_MATERIAL:
		return &g_project->_->materials->buffer[index]->meta;
	case META_CATEGORY_BRUSH:
		return &g_project->_->brushes->buffer[index]->meta;
	case META_CATEGORY_FONT:
		return &g_project->_->fonts->buffer[index]->meta;
	case META_CATEGORY_SOUND:
		return &g_project->_->sounds->buffer[index]->meta;
	case META_CATEGORY_LAYER:
		return &g_project->_->layers->buffer[index]->meta;
	default:
		return NULL;
	}
}

meta_t *meta_peek(meta_category_t category, i32 index) {
	if (category == META_CATEGORY_OBJECT) {
		return index >= 0 && index < meta_count(category) ? meta_object(g_project->_->paint_objects->buffer[index]) : NULL;
	}
	meta_t **slot = meta_slot(category, index);
	return slot != NULL ? *slot : NULL;
}

meta_t *meta_get(meta_category_t category, i32 index) {
	meta_t **slot = meta_slot(category, index);
	if (slot == NULL) {
		return NULL;
	}
	if (*slot == NULL) {
		*slot = meta_create();
	}
	return *slot;
}

void meta_swap(meta_category_t category, i32 index, meta_t **other) {
	meta_t **slot = meta_slot(category, index);
	if (slot != NULL) {
		meta_t *t = *slot;
		*slot     = *other;
		*other    = t;
	}
}

char *meta_lower_tmp(char *s) {
	size_t len = strlen(s);
	char  *r   = string_tmp_alloc((int)len + 1);
	for (size_t i = 0; i < len; ++i) {
		r[i] = (char)tolower((unsigned char)s[i]);
	}
	return r;
}

static char *meta_trim(char *s) {
	if (s == NULL) {
		return "";
	}
	i32 start = 0;
	i32 end   = string_length(s);
	while (start < end && (s[start] == ' ' || s[start] == '\t' || s[start] == '\n' || s[start] == '\r')) {
		start++;
	}
	while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\n' || s[end - 1] == '\r')) {
		end--;
	}
	char *r = string_tmp_alloc(end - start + 1);
	memcpy(r, s + start, end - start);
	return r;
}

static i32 meta_tag_index(meta_t *m, char *tag) {
	char *t = meta_lower_tmp(meta_trim(tag));
	for (i32 i = 0; m != NULL && m->tags != NULL && i < m->tags->length; ++i) {
		if (string_equals(meta_lower_tmp(m->tags->buffer[i]), t)) {
			return i;
		}
	}
	return -1;
}

void meta_add_tag(meta_t *m, char *tag) {
	char *t = meta_trim(tag);
	if (m == NULL || string_length(t) == 0 || meta_tag_index(m, t) >= 0) {
		return;
	}
	if (m->tags == NULL) {
		m->tags = string_array_create(0);
	}
	string_array_push(m->tags, string_copy(t));
}

void meta_remove_tag(meta_t *m, char *tag) {
	i32 i = meta_tag_index(m, tag);
	if (i < 0) {
		return;
	}
	free(m->tags->buffer[i]);
	array_splice(m->tags, i, 1);
}

void *meta_item(meta_category_t category, i32 index) {
	return index >= 0 && index < meta_count(category) ? meta_category_items(category)->buffer[index] : NULL;
}

i32 meta_item_index(meta_category_t category, void *item) {
	any_array_t *items = meta_category_items(category);
	return item != NULL && items != NULL ? array_index_of(items, item) : -1;
}

char *meta_item_name(meta_category_t category, i32 index) {
	void *item = meta_item(category, index);
	return item != NULL ? meta_category_item_name(category, item) : "";
}
