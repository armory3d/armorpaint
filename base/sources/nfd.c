// This software is provided 'as-is', without any express or implied
// warranty.  In no event will the authors be held liable for any damages
// arising from the use of this software.
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would be
//    appreciated but is not required.
// 2. Altered source versions must be plainly marked as such, and must not be
//    misrepresented as being the original software.
// 3. This notice may not be removed or altered from any source distribution.
// https://github.com/mlabbe/nativefiledialog

#ifdef WITH_NFD

#include "nfd.h"
#include "iron_global.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_errorstr[NFD_MAX_STRLEN] = {0};

/* public routines */

const char *NFD_GetError(void) {
	return g_errorstr;
}

size_t NFD_PathSet_GetCount(const nfdpathset_t *pathset) {
	assert(pathset);
	return pathset->count;
}

nfdchar_t *NFD_PathSet_GetPath(const nfdpathset_t *pathset, size_t num) {
	assert(pathset);
	assert(num < pathset->count);

	return pathset->buf + pathset->indices[num];
}

void NFD_PathSet_Free(nfdpathset_t *pathset) {
	assert(pathset);
	NFDi_Free(pathset->indices);
	NFDi_Free(pathset->buf);
}

/* internal routines */

void *NFDi_Malloc(size_t bytes) {
	void *ptr = malloc(bytes);
	if (!ptr)
		NFDi_SetError("NFDi_Malloc failed.");

	return ptr;
}

void NFDi_Free(void *ptr) {
	assert(ptr);
	free(ptr);
}

void NFDi_SetError(const char *msg) {
	int bTruncate = NFDi_SafeStrncpy(g_errorstr, msg, NFD_MAX_STRLEN);
	assert(!bTruncate);
	_NFD_UNUSED(bTruncate);
}

int NFDi_SafeStrncpy(char *dst, const char *src, size_t maxCopy) {
	size_t n = maxCopy;
	char  *d = dst;

	assert(src);
	assert(dst);

	while (n > 0 && *src != '\0') {
		*d++ = *src++;
		--n;
	}

	/* Truncation case -
	   terminate string and return true */
	if (n == 0) {
		dst[maxCopy - 1] = '\0';
		return 1;
	}

	/* No truncation.  Append a single NULL and return. */
	*d = '\0';
	return 0;
}

/* adapted from microutf8 */
int32_t NFDi_UTF8_Strlen(const nfdchar_t *str) {
	/* This function doesn't properly check validity of UTF-8 character
	sequence, it is supposed to use only with valid UTF-8 strings. */

	int32_t   character_count = 0;
	int32_t   i               = 0; /* Counter used to iterate over string. */
	nfdchar_t maybe_bom[4];

	/* If there is UTF-8 BOM ignore it. */
	if (strlen(str) > 2) {
		strncpy(maybe_bom, str, 3);
		maybe_bom[3] = 0;
		if (strcmp(maybe_bom, (nfdchar_t *)NFD_UTF8_BOM) == 0)
			i += 3;
	}

	while (str[i]) {
		if (str[i] >> 7 == 0) {
			/* If bit pattern begins with 0 we have ascii character. */
			++character_count;
		}
		else if (str[i] >> 6 == 3) {
			/* If bit pattern begins with 11 it is beginning of UTF-8 byte sequence. */
			++character_count;
		}
		else if (str[i] >> 6 == 2)
			; /* If bit pattern begins with 10 it is middle of utf-8 byte sequence. */
		else {
			/* In any other case this is not valid UTF-8. */
			return -1;
		}
		++i;
	}

	return character_count;
}

int NFDi_IsFilterSegmentChar(char ch) {
	return (ch == ',' || ch == ';' || ch == '\0');
}

#ifdef IRON_LINUX

#include <dlfcn.h>
#include <unistd.h>

typedef uint32_t              dbus_uint32_t;
typedef uint32_t              dbus_bool_t;
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage    DBusMessage;

typedef struct {
	const char  *name;
	const char  *message;
	unsigned int dummy1 : 1;
	unsigned int dummy2 : 1;
	unsigned int dummy3 : 1;
	unsigned int dummy4 : 1;
	unsigned int dummy5 : 1;
	void        *padding1;
} DBusError;

typedef struct {
	void         *dummy1;
	void         *dummy2;
	dbus_uint32_t dummy3;
	int           dummy4;
	int           dummy5;
	int           dummy6;
	int           dummy7;
	int           dummy8;
	int           dummy9;
	int           dummy10;
	int           dummy11;
	int           pad1;
	void         *pad2;
	void         *pad3;
} DBusMessageIter;

#define DBUS_BUS_SESSION      0
#define DBUS_TYPE_BYTE        ((int)'y')
#define DBUS_TYPE_BOOLEAN     ((int)'b')
#define DBUS_TYPE_UINT32      ((int)'u')
#define DBUS_TYPE_STRING      ((int)'s')
#define DBUS_TYPE_OBJECT_PATH ((int)'o')
#define DBUS_TYPE_ARRAY       ((int)'a')
#define DBUS_TYPE_VARIANT     ((int)'v')
#define DBUS_TYPE_STRUCT      ((int)'r')
#define DBUS_TYPE_DICT_ENTRY  ((int)'e')

static void (*p_dbus_error_init)(DBusError *);
static dbus_bool_t (*p_dbus_error_is_set)(const DBusError *);
static void (*p_dbus_error_free)(DBusError *);
static DBusConnection *(*p_dbus_bus_get_private)(int, DBusError *);
static void (*p_dbus_bus_add_match)(DBusConnection *, const char *, DBusError *);
static DBusMessage *(*p_dbus_connection_send_with_reply_and_block)(DBusConnection *, DBusMessage *, int, DBusError *);
static dbus_bool_t (*p_dbus_connection_read_write)(DBusConnection *, int);
static DBusMessage *(*p_dbus_connection_pop_message)(DBusConnection *);
static void (*p_dbus_connection_close)(DBusConnection *);
static void (*p_dbus_connection_unref)(DBusConnection *);
static DBusMessage *(*p_dbus_message_new_method_call)(const char *, const char *, const char *, const char *);
static dbus_bool_t (*p_dbus_message_is_signal)(DBusMessage *, const char *, const char *);
static const char *(*p_dbus_message_get_path)(DBusMessage *);
static void (*p_dbus_message_unref)(DBusMessage *);
static dbus_bool_t (*p_dbus_message_iter_init)(DBusMessage *, DBusMessageIter *);
static void (*p_dbus_message_iter_init_append)(DBusMessage *, DBusMessageIter *);
static int (*p_dbus_message_iter_get_arg_type)(DBusMessageIter *);
static void (*p_dbus_message_iter_recurse)(DBusMessageIter *, DBusMessageIter *);
static void (*p_dbus_message_iter_get_basic)(DBusMessageIter *, void *);
static dbus_bool_t (*p_dbus_message_iter_next)(DBusMessageIter *);
static dbus_bool_t (*p_dbus_message_iter_append_basic)(DBusMessageIter *, int, const void *);
static dbus_bool_t (*p_dbus_message_iter_append_fixed_array)(DBusMessageIter *, int, const void *, int);
static dbus_bool_t (*p_dbus_message_iter_open_container)(DBusMessageIter *, int, const char *, DBusMessageIter *);
static dbus_bool_t (*p_dbus_message_iter_close_container)(DBusMessageIter *, DBusMessageIter *);

static bool nfd_dbus_load(void) {
	static int loaded = 0; // 0 - not tried, 1 - ok, -1 - failed
	if (loaded != 0) {
		return loaded == 1;
	}
	loaded    = -1;
	void *lib = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
	if (lib == NULL) {
		return false;
	}
#define LOAD_DBUS_SYM(fn)                              \
	*(void **)(&p_##fn) = dlsym(lib, #fn);             \
	if (p_##fn == NULL) {                              \
		return false;                                  \
	}
	LOAD_DBUS_SYM(dbus_error_init)
	LOAD_DBUS_SYM(dbus_error_is_set)
	LOAD_DBUS_SYM(dbus_error_free)
	LOAD_DBUS_SYM(dbus_bus_get_private)
	LOAD_DBUS_SYM(dbus_bus_add_match)
	LOAD_DBUS_SYM(dbus_connection_send_with_reply_and_block)
	LOAD_DBUS_SYM(dbus_connection_read_write)
	LOAD_DBUS_SYM(dbus_connection_pop_message)
	LOAD_DBUS_SYM(dbus_connection_close)
	LOAD_DBUS_SYM(dbus_connection_unref)
	LOAD_DBUS_SYM(dbus_message_new_method_call)
	LOAD_DBUS_SYM(dbus_message_is_signal)
	LOAD_DBUS_SYM(dbus_message_get_path)
	LOAD_DBUS_SYM(dbus_message_unref)
	LOAD_DBUS_SYM(dbus_message_iter_init)
	LOAD_DBUS_SYM(dbus_message_iter_init_append)
	LOAD_DBUS_SYM(dbus_message_iter_get_arg_type)
	LOAD_DBUS_SYM(dbus_message_iter_recurse)
	LOAD_DBUS_SYM(dbus_message_iter_get_basic)
	LOAD_DBUS_SYM(dbus_message_iter_next)
	LOAD_DBUS_SYM(dbus_message_iter_append_basic)
	LOAD_DBUS_SYM(dbus_message_iter_append_fixed_array)
	LOAD_DBUS_SYM(dbus_message_iter_open_container)
	LOAD_DBUS_SYM(dbus_message_iter_close_container)
#undef LOAD_DBUS_SYM
	loaded = 1;
	return true;
}

static void portal_opt_string(DBusMessageIter *dict, const char *key, const char *val) {
	DBusMessageIter entry, variant;
	p_dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
	p_dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
	p_dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant);
	p_dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &val);
	p_dbus_message_iter_close_container(&entry, &variant);
	p_dbus_message_iter_close_container(dict, &entry);
}

static void portal_opt_bool(DBusMessageIter *dict, const char *key, dbus_bool_t val) {
	DBusMessageIter entry, variant;
	p_dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
	p_dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
	p_dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &variant);
	p_dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &val);
	p_dbus_message_iter_close_container(&entry, &variant);
	p_dbus_message_iter_close_container(dict, &entry);
}

static void portal_opt_folder(DBusMessageIter *dict, const char *path) {
	if (path == NULL || path[0] == '\0') {
		return;
	}
	const char     *key = "current_folder";
	DBusMessageIter entry, variant, arr;
	p_dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
	p_dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
	p_dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "ay", &variant);
	p_dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "y", &arr);
	p_dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &path, (int)strlen(path) + 1);
	p_dbus_message_iter_close_container(&variant, &arr);
	p_dbus_message_iter_close_container(&entry, &variant);
	p_dbus_message_iter_close_container(dict, &entry);
}

static void portal_append_rule(DBusMessageIter *rules, const char *pattern) {
	DBusMessageIter rule;
	dbus_uint32_t   glob_type = 0;
	p_dbus_message_iter_open_container(rules, DBUS_TYPE_STRUCT, NULL, &rule);
	p_dbus_message_iter_append_basic(&rule, DBUS_TYPE_UINT32, &glob_type);
	p_dbus_message_iter_append_basic(&rule, DBUS_TYPE_STRING, &pattern);
	p_dbus_message_iter_close_container(rules, &rule);
}

static void portal_opt_filters(DBusMessageIter *dict, const char *filterList) {
	if (filterList == NULL || filterList[0] == '\0') {
		return;
	}

	const char     *key = "filters";
	DBusMessageIter entry, variant, filters;
	p_dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
	p_dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
	p_dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "a(sa(us))", &variant);
	p_dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "(sa(us))", &filters);

	const char *group = filterList;
	while (*group != '\0') {
		const char *group_end = strchr(group, ';');
		if (group_end == NULL) {
			group_end = group + strlen(group);
		}

		// Build display name (e.g. "png, jpg")
		char        name[NFD_MAX_STRLEN] = {0};
		size_t      name_len             = 0;
		const char *p                    = group;
		while (p < group_end) {
			const char *tok_end = p;
			while (tok_end < group_end && *tok_end != ',') {
				++tok_end;
			}
			size_t tok_len = (size_t)(tok_end - p);
			if (tok_len > 0) {
				if (name_len > 0 && name_len + 2 < sizeof(name)) {
					name[name_len++] = ',';
					name[name_len++] = ' ';
				}
				if (name_len + tok_len < sizeof(name)) {
					memcpy(name + name_len, p, tok_len);
					name_len += tok_len;
				}
			}
			p = (tok_end < group_end) ? tok_end + 1 : group_end;
		}
		name[name_len] = '\0';

		if (name_len > 0) {
			DBusMessageIter fstruct, rules;
			const char     *name_ptr = name;
			p_dbus_message_iter_open_container(&filters, DBUS_TYPE_STRUCT, NULL, &fstruct);
			p_dbus_message_iter_append_basic(&fstruct, DBUS_TYPE_STRING, &name_ptr);
			p_dbus_message_iter_open_container(&fstruct, DBUS_TYPE_ARRAY, "(us)", &rules);

			p = group;
			while (p < group_end) {
				const char *tok_end = p;
				while (tok_end < group_end && *tok_end != ',') {
					++tok_end;
				}
				size_t tok_len = (size_t)(tok_end - p);
				if (tok_len > 0 && tok_len + 3 < NFD_MAX_STRLEN) {
					char pat[NFD_MAX_STRLEN];
					pat[0] = '*';
					pat[1] = '.';
					memcpy(pat + 2, p, tok_len);
					pat[2 + tok_len] = '\0';
					portal_append_rule(&rules, pat);
				}
				p = (tok_end < group_end) ? tok_end + 1 : group_end;
			}

			p_dbus_message_iter_close_container(&fstruct, &rules);
			p_dbus_message_iter_close_container(&filters, &fstruct);
		}

		group = (*group_end == ';') ? group_end + 1 : group_end;
	}

	// Append wildcard filter
	{
		DBusMessageIter fstruct, rules;
		const char     *all_name = "*.*";
		p_dbus_message_iter_open_container(&filters, DBUS_TYPE_STRUCT, NULL, &fstruct);
		p_dbus_message_iter_append_basic(&fstruct, DBUS_TYPE_STRING, &all_name);
		p_dbus_message_iter_open_container(&fstruct, DBUS_TYPE_ARRAY, "(us)", &rules);
		portal_append_rule(&rules, "*");
		p_dbus_message_iter_close_container(&fstruct, &rules);
		p_dbus_message_iter_close_container(&filters, &fstruct);
	}

	p_dbus_message_iter_close_container(&variant, &filters);
	p_dbus_message_iter_close_container(&entry, &variant);
	p_dbus_message_iter_close_container(dict, &entry);
}

static int hex_val(char c) {
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static size_t portal_uri_to_path(const char *uri, char *dst) {
	if (strncmp(uri, "file://", 7) == 0) {
		uri += 7;
	}
	size_t n = 0;
	while (*uri != '\0') {
		if (uri[0] == '%' && uri[1] != '\0' && uri[2] != '\0') {
			int hi = hex_val(uri[1]);
			int lo = hex_val(uri[2]);
			if (hi >= 0 && lo >= 0) {
				if (dst != NULL) {
					dst[n] = (char)((hi << 4) | lo);
				}
				n++;
				uri += 3;
				continue;
			}
		}
		if (dst != NULL) {
			dst[n] = *uri;
		}
		n++;
		uri++;
	}
	if (dst != NULL) {
		dst[n] = '\0';
	}
	return n;
}

static nfdresult_t portal_parse_response(DBusMessage *msg, nfdchar_t **outPath, nfdpathset_t *outPaths) {
	DBusMessageIter iter;
	if (!p_dbus_message_iter_init(msg, &iter) || p_dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_UINT32) {
		return NFD_ERROR;
	}
	dbus_uint32_t code = 1;
	p_dbus_message_iter_get_basic(&iter, &code);
	if (code != 0) {
		return NFD_CANCEL;
	}

	if (!p_dbus_message_iter_next(&iter) || p_dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) {
		return NFD_ERROR;
	}

	DBusMessageIter dict;
	p_dbus_message_iter_recurse(&iter, &dict);
	while (p_dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
		DBusMessageIter entry;
		p_dbus_message_iter_recurse(&dict, &entry);
		const char *key = NULL;
		p_dbus_message_iter_get_basic(&entry, &key);
		if (key != NULL && strcmp(key, "uris") == 0 && p_dbus_message_iter_next(&entry) && p_dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
			DBusMessageIter variant;
			p_dbus_message_iter_recurse(&entry, &variant);
			if (p_dbus_message_iter_get_arg_type(&variant) != DBUS_TYPE_ARRAY) {
				return NFD_ERROR;
			}

			if (outPath != NULL) {
				DBusMessageIter uris;
				p_dbus_message_iter_recurse(&variant, &uris);
				if (p_dbus_message_iter_get_arg_type(&uris) != DBUS_TYPE_STRING) {
					return NFD_CANCEL;
				}
				const char *uri = NULL;
				p_dbus_message_iter_get_basic(&uris, &uri);
				size_t len = portal_uri_to_path(uri, NULL);
				*outPath   = NFDi_Malloc(len + 1);
				if (*outPath == NULL) {
					return NFD_ERROR;
				}
				portal_uri_to_path(uri, *outPath);
				return NFD_OKAY;
			}

			// Multiple paths: first pass counts and measures total buffer size
			size_t          count   = 0;
			size_t          bufSize = 0;
			DBusMessageIter uris;
			p_dbus_message_iter_recurse(&variant, &uris);
			while (p_dbus_message_iter_get_arg_type(&uris) == DBUS_TYPE_STRING) {
				const char *uri = NULL;
				p_dbus_message_iter_get_basic(&uris, &uri);
				bufSize += portal_uri_to_path(uri, NULL) + 1;
				count++;
				p_dbus_message_iter_next(&uris);
			}
			if (count == 0) {
				return NFD_CANCEL;
			}

			outPaths->count   = count;
			outPaths->indices = NFDi_Malloc(sizeof(size_t) * count);
			outPaths->buf     = NFDi_Malloc(sizeof(nfdchar_t) * bufSize);
			if (outPaths->indices == NULL || outPaths->buf == NULL) {
				if (outPaths->indices != NULL) {
					NFDi_Free(outPaths->indices);
				}
				if (outPaths->buf != NULL) {
					NFDi_Free(outPaths->buf);
				}
				return NFD_ERROR;
			}

			size_t offset = 0;
			size_t idx    = 0;
			p_dbus_message_iter_recurse(&variant, &uris);
			while (p_dbus_message_iter_get_arg_type(&uris) == DBUS_TYPE_STRING) {
				const char *uri = NULL;
				p_dbus_message_iter_get_basic(&uris, &uri);
				outPaths->indices[idx++] = offset;
				offset += portal_uri_to_path(uri, outPaths->buf + offset) + 1;
				p_dbus_message_iter_next(&uris);
			}
			return NFD_OKAY;
		}
		p_dbus_message_iter_next(&dict);
	}
	return NFD_CANCEL;
}

static nfdresult_t portal_file_dialog(const char *method, const char *title, const char *filterList, const char *defaultPath, bool multiple, bool directory,
                                      nfdchar_t **outPath, nfdpathset_t *outPaths) {
	if (!nfd_dbus_load()) {
		NFDi_SetError("Failed to load libdbus-1.so.3");
		return NFD_ERROR;
	}

	DBusError err;
	p_dbus_error_init(&err);
	DBusConnection *conn = p_dbus_bus_get_private(DBUS_BUS_SESSION, &err);
	if (conn == NULL || p_dbus_error_is_set(&err)) {
		NFDi_SetError("Failed to connect to D-Bus session bus");
		p_dbus_error_free(&err);
		if (conn != NULL) {
			p_dbus_connection_close(conn);
			p_dbus_connection_unref(conn);
		}
		return NFD_ERROR;
	}

	p_dbus_bus_add_match(conn, "type='signal',interface='org.freedesktop.portal.Request',member='Response'", &err);
	if (p_dbus_error_is_set(&err)) {
		NFDi_SetError("Failed to subscribe to portal response");
		p_dbus_error_free(&err);
		p_dbus_connection_close(conn);
		p_dbus_connection_unref(conn);
		return NFD_ERROR;
	}

	DBusMessage *msg = p_dbus_message_new_method_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.FileChooser", method);
	if (msg == NULL) {
		NFDi_SetError("Failed to create D-Bus message");
		p_dbus_connection_close(conn);
		p_dbus_connection_unref(conn);
		return NFD_ERROR;
	}

	static unsigned int token_counter = 0;
	char                token[64];
	snprintf(token, sizeof(token), "armory_%u_%u", (unsigned int)getpid(), ++token_counter);

	const char     *parent = "";
	DBusMessageIter args, opts;
	p_dbus_message_iter_init_append(msg, &args);
	p_dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &parent);
	p_dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &title);
	p_dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);
	portal_opt_string(&opts, "handle_token", token);
	portal_opt_bool(&opts, "modal", 1);
	if (multiple) {
		portal_opt_bool(&opts, "multiple", 1);
	}
	if (directory) {
		portal_opt_bool(&opts, "directory", 1);
	}
	portal_opt_folder(&opts, defaultPath);
	portal_opt_filters(&opts, filterList);
	p_dbus_message_iter_close_container(&args, &opts);

	DBusMessage *reply = p_dbus_connection_send_with_reply_and_block(conn, msg, -1, &err);
	p_dbus_message_unref(msg);
	if (reply == NULL || p_dbus_error_is_set(&err)) {
		NFDi_SetError("xdg-desktop-portal FileChooser call failed");
		p_dbus_error_free(&err);
		if (reply != NULL) {
			p_dbus_message_unref(reply);
		}
		p_dbus_connection_close(conn);
		p_dbus_connection_unref(conn);
		return NFD_ERROR;
	}

	char            request_path[512] = {0};
	DBusMessageIter reply_iter;
	if (p_dbus_message_iter_init(reply, &reply_iter) && p_dbus_message_iter_get_arg_type(&reply_iter) == DBUS_TYPE_OBJECT_PATH) {
		const char *path = NULL;
		p_dbus_message_iter_get_basic(&reply_iter, &path);
		if (path != NULL) {
			NFDi_SafeStrncpy(request_path, path, sizeof(request_path));
		}
	}
	p_dbus_message_unref(reply);

	if (request_path[0] == '\0') {
		NFDi_SetError("Portal did not return a request handle");
		p_dbus_connection_close(conn);
		p_dbus_connection_unref(conn);
		return NFD_ERROR;
	}

	nfdresult_t result = NFD_ERROR;
	bool        done   = false;
	while (!done && p_dbus_connection_read_write(conn, -1)) {
		DBusMessage *incoming;
		while ((incoming = p_dbus_connection_pop_message(conn)) != NULL) {
			if (p_dbus_message_is_signal(incoming, "org.freedesktop.portal.Request", "Response")) {
				const char *sig_path = p_dbus_message_get_path(incoming);
				if (sig_path != NULL && strcmp(sig_path, request_path) == 0) {
					result = portal_parse_response(incoming, outPath, outPaths);
					done   = true;
				}
			}
			p_dbus_message_unref(incoming);
			if (done) {
				break;
			}
		}
	}

	p_dbus_connection_close(conn);
	p_dbus_connection_unref(conn);
	return result;
}

/* public */

nfdresult_t NFD_OpenDialog(const nfdchar_t *filterList, const nfdchar_t *defaultPath, nfdchar_t **outPath) {
	return portal_file_dialog("OpenFile", "Open File", filterList, defaultPath, false, false, outPath, NULL);
}

nfdresult_t NFD_OpenDialogMultiple(const nfdchar_t *filterList, const nfdchar_t *defaultPath, nfdpathset_t *outPaths) {
	return portal_file_dialog("OpenFile", "Open Files", filterList, defaultPath, true, false, NULL, outPaths);
}

nfdresult_t NFD_SaveDialog(const nfdchar_t *filterList, const nfdchar_t *defaultPath, nfdchar_t **outPath) {
	return portal_file_dialog("SaveFile", "Save File", filterList, defaultPath, false, false, outPath, NULL);
}

nfdresult_t NFD_PickFolder(const nfdchar_t *defaultPath, nfdchar_t **outPath) {
	return portal_file_dialog("OpenFile", "Select Folder", NULL, defaultPath, false, true, outPath, NULL);
}

#endif

#ifdef IRON_WINDOWS

/* only locally define UNICODE in this compilation unit */
#ifndef UNICODE
#define UNICODE
#endif

#include <shobjidl.h>
#include <wchar.h>
#include <windows.h>

#define COM_INITFLAGS COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE

static BOOL COMIsInitialized(HRESULT coResult) {
	if (coResult == RPC_E_CHANGED_MODE) {
		// If COM was previously initialized with different init flags,
		// NFD still needs to operate. Eat this warning.
		return TRUE;
	}

	return SUCCEEDED(coResult);
}

static HRESULT COMInit(void) {
	return CoInitializeEx(NULL, COM_INITFLAGS);
}

static void COMUninit(HRESULT coResult) {
	// do not uninitialize if RPC_E_CHANGED_MODE occurred -- this
	// case does not refcount COM.
	if (SUCCEEDED(coResult))
		CoUninitialize();
}

// allocs the space in outPath -- call free()
static void CopyWCharToNFDChar(const wchar_t *inStr, nfdchar_t **outStr) {
	int inStrCharacterCount = (int)(wcslen(inStr));
	int bytesNeeded         = WideCharToMultiByte(CP_UTF8, 0, inStr, inStrCharacterCount, NULL, 0, NULL, NULL);
	assert(bytesNeeded);
	bytesNeeded += 1;

	*outStr = (nfdchar_t *)NFDi_Malloc(bytesNeeded);
	if (!*outStr)
		return;

	int bytesWritten = WideCharToMultiByte(CP_UTF8, 0, inStr, -1, *outStr, bytesNeeded, NULL, NULL);
	assert(bytesWritten);
	_NFD_UNUSED(bytesWritten);
}

/* includes NULL terminator byte in return */
static size_t GetUTF8ByteCountForWChar(const wchar_t *str) {
	size_t bytesNeeded = WideCharToMultiByte(CP_UTF8, 0, str, -1, NULL, 0, NULL, NULL);
	assert(bytesNeeded);
	return bytesNeeded + 1;
}

// write to outPtr -- no free() necessary.
static int CopyWCharToExistingNFDCharBuffer(const wchar_t *inStr, nfdchar_t *outPtr) {
	int bytesNeeded = (int)(GetUTF8ByteCountForWChar(inStr));

	/* invocation copies null term */
	int bytesWritten = WideCharToMultiByte(CP_UTF8, 0, inStr, -1, outPtr, bytesNeeded, NULL, 0);
	assert(bytesWritten);

	return bytesWritten;
}

// allocs the space in outStr -- call free()
static void CopyNFDCharToWChar(const nfdchar_t *inStr, wchar_t **outStr) {
	int inStrByteCount = (int)(strlen(inStr));
	int charsNeeded    = MultiByteToWideChar(CP_UTF8, 0, inStr, inStrByteCount, NULL, 0);
	assert(charsNeeded);
	assert(!*outStr);
	charsNeeded += 1; // terminator

	*outStr = (wchar_t *)NFDi_Malloc(charsNeeded * sizeof(wchar_t));
	if (!*outStr)
		return;

	int ret                    = MultiByteToWideChar(CP_UTF8, 0, inStr, inStrByteCount, *outStr, charsNeeded);
	(*outStr)[charsNeeded - 1] = '\0';

#ifdef _DEBUG
	int inStrCharacterCount = (int)(NFDi_UTF8_Strlen(inStr));
	assert(ret == inStrCharacterCount);
#else
	_NFD_UNUSED(ret);
#endif
}

/* ext is in format "jpg", no wildcards or separators */
static int AppendExtensionToSpecBuf(const char *ext, char *specBuf, size_t specBufLen) {
	const char SEP[] = ";";
	assert(specBufLen > strlen(ext) + 3);

	if (strlen(specBuf) > 0) {
		strncat(specBuf, SEP, specBufLen - strlen(specBuf) - 1);
		specBufLen += strlen(SEP);
	}

	char extWildcard[NFD_MAX_STRLEN];
	int  bytesWritten = sprintf_s(extWildcard, NFD_MAX_STRLEN, "*.%s", ext);
	assert(bytesWritten == (int)(strlen(ext) + 2));
	_NFD_UNUSED(bytesWritten);

	strncat(specBuf, extWildcard, specBufLen - strlen(specBuf) - 1);

	return NFD_OKAY;
}

static nfdresult_t AddFiltersToDialog(IFileDialog *fileOpenDialog, const char *filterList) {
	const wchar_t WILDCARD[] = L"*.*";

	if (!filterList || strlen(filterList) == 0)
		return NFD_OKAY;

	// Count rows to alloc
	UINT        filterCount = 1; /* guaranteed to have one filter on a correct, non-empty parse */
	const char *p_filterList;
	for (p_filterList = filterList; *p_filterList; ++p_filterList) {
		if (*p_filterList == ';')
			++filterCount;
	}

	/* filterCount plus 1 because we hardcode the *.* wildcard after the while loop */
	COMDLG_FILTERSPEC *specList = (COMDLG_FILTERSPEC *)NFDi_Malloc(sizeof(COMDLG_FILTERSPEC) * ((size_t)filterCount + 1));
	if (!specList) {
		return NFD_ERROR;
	}
	for (UINT i = 0; i < filterCount + 1; ++i) {
		specList[i].pszName = NULL;
		specList[i].pszSpec = NULL;
	}

	size_t specIdx                = 0;
	p_filterList                  = filterList;
	char  typebuf[NFD_MAX_STRLEN] = {0}; /* one per comma or semicolon */
	char *p_typebuf               = typebuf;

	char specbuf[NFD_MAX_STRLEN] = {0}; /* one per semicolon */

	while (1) {
		if (NFDi_IsFilterSegmentChar(*p_filterList)) {
			/* append a type to the specbuf (pending filter) */
			AppendExtensionToSpecBuf(typebuf, specbuf, NFD_MAX_STRLEN);

			p_typebuf = typebuf;
			memset(typebuf, 0, sizeof(char) * NFD_MAX_STRLEN);
		}

		if (*p_filterList == ';' || *p_filterList == '\0') {
			/* end of filter -- add it to specList */

			CopyNFDCharToWChar(specbuf, (wchar_t **)&specList[specIdx].pszName);
			CopyNFDCharToWChar(specbuf, (wchar_t **)&specList[specIdx].pszSpec);

			memset(specbuf, 0, sizeof(char) * NFD_MAX_STRLEN);
			++specIdx;
			if (specIdx == filterCount)
				break;
		}

		if (!NFDi_IsFilterSegmentChar(*p_filterList)) {
			*p_typebuf = *p_filterList;
			++p_typebuf;
		}

		++p_filterList;
	}

	/* Add wildcard */
	specList[specIdx].pszSpec = WILDCARD;
	specList[specIdx].pszName = WILDCARD;

	fileOpenDialog->lpVtbl->SetFileTypes(fileOpenDialog, filterCount + 1, specList);

	/* free speclist */
	for (size_t i = 0; i < filterCount; ++i) {
		NFDi_Free((void *)specList[i].pszSpec);
	}
	NFDi_Free(specList);

	return NFD_OKAY;
}

static nfdresult_t AllocPathSet(IShellItemArray *shellItems, nfdpathset_t *pathSet) {
	const char ERRORMSG[] = "Error allocating pathset.";

	assert(shellItems);
	assert(pathSet);

	// How many items in shellItems?
	DWORD   numShellItems;
	HRESULT result = shellItems->lpVtbl->GetCount(shellItems, &numShellItems);
	if (!SUCCEEDED(result)) {
		NFDi_SetError(ERRORMSG);
		return NFD_ERROR;
	}

	pathSet->count = (size_t)(numShellItems);
	assert(pathSet->count > 0);

	pathSet->indices = (size_t *)NFDi_Malloc(sizeof(size_t) * pathSet->count);
	if (!pathSet->indices) {
		return NFD_ERROR;
	}

	/* count the total bytes needed for buf */
	size_t bufSize = 0;
	for (DWORD i = 0; i < numShellItems; ++i) {
		IShellItem *shellItem;
		result = shellItems->lpVtbl->GetItemAt(shellItems, i, &shellItem);
		if (!SUCCEEDED(result)) {
			NFDi_SetError(ERRORMSG);
			return NFD_ERROR;
		}

		// Confirm SFGAO_FILESYSTEM is true for this shellitem, or ignore it.
		SFGAOF attribs;
		result = shellItem->lpVtbl->GetAttributes(shellItem, SFGAO_FILESYSTEM, &attribs);
		if (!SUCCEEDED(result)) {
			NFDi_SetError(ERRORMSG);
			return NFD_ERROR;
		}
		if (!(attribs & SFGAO_FILESYSTEM))
			continue;

		LPWSTR name;
		shellItem->lpVtbl->GetDisplayName(shellItem, SIGDN_FILESYSPATH, &name);

		// Calculate length of name with UTF-8 encoding
		bufSize += GetUTF8ByteCountForWChar(name);

		CoTaskMemFree(name);
	}

	assert(bufSize);

	pathSet->buf = (nfdchar_t *)NFDi_Malloc(sizeof(nfdchar_t) * bufSize);
	memset(pathSet->buf, 0, sizeof(nfdchar_t) * bufSize);

	/* fill buf */
	nfdchar_t *p_buf = pathSet->buf;
	for (DWORD i = 0; i < numShellItems; ++i) {
		IShellItem *shellItem;
		result = shellItems->lpVtbl->GetItemAt(shellItems, i, &shellItem);
		if (!SUCCEEDED(result)) {
			NFDi_SetError(ERRORMSG);
			return NFD_ERROR;
		}

		// Confirm SFGAO_FILESYSTEM is true for this shellitem, or ignore it.
		SFGAOF attribs;
		result = shellItem->lpVtbl->GetAttributes(shellItem, SFGAO_FILESYSTEM, &attribs);
		if (!SUCCEEDED(result)) {
			NFDi_SetError(ERRORMSG);
			return NFD_ERROR;
		}
		if (!(attribs & SFGAO_FILESYSTEM))
			continue;

		LPWSTR name;
		shellItem->lpVtbl->GetDisplayName(shellItem, SIGDN_FILESYSPATH, &name);

		int bytesWritten = CopyWCharToExistingNFDCharBuffer(name, p_buf);
		CoTaskMemFree(name);

		ptrdiff_t index = p_buf - pathSet->buf;
		assert(index >= 0);
		pathSet->indices[i] = (size_t)(index);

		p_buf += bytesWritten;
	}

	return NFD_OKAY;
}

static nfdresult_t SetDefaultPath(IFileDialog *dialog, const char *defaultPath) {
	if (!defaultPath || strlen(defaultPath) == 0)
		return NFD_OKAY;

	wchar_t *defaultPathW = {0};
	CopyNFDCharToWChar(defaultPath, &defaultPathW);

	IShellItem *folder;
	HRESULT     result = SHCreateItemFromParsingName(defaultPathW, NULL, &IID_IShellItem, (void **)&folder);

	// Valid non results.
	if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || result == HRESULT_FROM_WIN32(ERROR_INVALID_DRIVE)) {
		NFDi_Free(defaultPathW);
		return NFD_OKAY;
	}

	if (!SUCCEEDED(result)) {
		NFDi_SetError("Error creating ShellItem");
		NFDi_Free(defaultPathW);
		return NFD_ERROR;
	}

	// Could also call SetDefaultFolder(), but this guarantees defaultPath -- more consistency across API.
	dialog->lpVtbl->SetFolder(dialog, folder);

	NFDi_Free(defaultPathW);
	folder->lpVtbl->Release(folder);

	return NFD_OKAY;
}

/* public */

nfdresult_t NFD_OpenDialog(const nfdchar_t *filterList, const nfdchar_t *defaultPath, nfdchar_t **outPath) {
	nfdresult_t nfdResult = NFD_ERROR;

	HRESULT coResult = COMInit();
	if (!COMIsInitialized(coResult)) {
		NFDi_SetError("Could not initialize COM.");
		return nfdResult;
	}

	// Create dialog
	IFileOpenDialog *fileOpenDialog;
	HRESULT          result = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL, &IID_IFileOpenDialog, (void **)(&fileOpenDialog));

	if (!SUCCEEDED(result)) {
		NFDi_SetError("Could not create dialog.");
		goto end;
	}

	// Build the filter list
	if (!AddFiltersToDialog(fileOpenDialog, filterList)) {
		goto end;
	}

	// Set the default path
	if (!SetDefaultPath(fileOpenDialog, defaultPath)) {
		goto end;
	}

	// Show the dialog.
	result = fileOpenDialog->lpVtbl->Show(fileOpenDialog, NULL);
	if (SUCCEEDED(result)) {
		// Get the file name
		IShellItem *shellItem;
		result = fileOpenDialog->lpVtbl->GetResult(fileOpenDialog, &shellItem);
		if (!SUCCEEDED(result)) {
			NFDi_SetError("Could not get shell item from dialog.");
			goto end;
		}
		wchar_t *filePath;
		result = shellItem->lpVtbl->GetDisplayName(shellItem, SIGDN_FILESYSPATH, &filePath);
		if (!SUCCEEDED(result)) {
			NFDi_SetError("Could not get file path for selected.");
			shellItem->lpVtbl->Release(shellItem);
			goto end;
		}

		CopyWCharToNFDChar(filePath, outPath);
		CoTaskMemFree(filePath);
		if (!*outPath) {
			/* error is malloc-based, error message would be redundant */
			shellItem->lpVtbl->Release(shellItem);
			goto end;
		}

		nfdResult = NFD_OKAY;
		shellItem->lpVtbl->Release(shellItem);
	}
	else if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
		nfdResult = NFD_CANCEL;
	}
	else {
		NFDi_SetError("File dialog box show failed.");
		nfdResult = NFD_ERROR;
	}

end:
	if (fileOpenDialog)
		fileOpenDialog->lpVtbl->Release(fileOpenDialog);

	COMUninit(coResult);

	return nfdResult;
}

nfdresult_t NFD_OpenDialogMultiple(const nfdchar_t *filterList, const nfdchar_t *defaultPath, nfdpathset_t *outPaths) {
	nfdresult_t nfdResult = NFD_ERROR;

	HRESULT coResult = COMInit();
	if (!COMIsInitialized(coResult)) {
		NFDi_SetError("Could not initialize COM.");
		return nfdResult;
	}

	// Create dialog
	IFileOpenDialog *fileOpenDialog;
	HRESULT          result = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL, &IID_IFileOpenDialog, (void **)(&fileOpenDialog));

	if (!SUCCEEDED(result)) {
		fileOpenDialog = NULL;
		NFDi_SetError("Could not create dialog.");
		goto end;
	}

	// Build the filter list
	if (!AddFiltersToDialog(fileOpenDialog, filterList)) {
		goto end;
	}

	// Set the default path
	if (!SetDefaultPath(fileOpenDialog, defaultPath)) {
		goto end;
	}

	// Set a flag for multiple options
	DWORD dwFlags;
	result = fileOpenDialog->lpVtbl->GetOptions(fileOpenDialog, &dwFlags);
	if (!SUCCEEDED(result)) {
		NFDi_SetError("Could not get options.");
		goto end;
	}
	result = fileOpenDialog->lpVtbl->SetOptions(fileOpenDialog, dwFlags | FOS_ALLOWMULTISELECT);
	if (!SUCCEEDED(result)) {
		NFDi_SetError("Could not set options.");
		goto end;
	}

	// Show the dialog.
	result = fileOpenDialog->lpVtbl->Show(fileOpenDialog, NULL);
	if (SUCCEEDED(result)) {
		IShellItemArray *shellItems;
		result = fileOpenDialog->lpVtbl->GetResults(fileOpenDialog, &shellItems);
		if (!SUCCEEDED(result)) {
			NFDi_SetError("Could not get shell items.");
			goto end;
		}

		if (AllocPathSet(shellItems, outPaths) == NFD_ERROR) {
			shellItems->lpVtbl->Release(shellItems);
			goto end;
		}

		shellItems->lpVtbl->Release(shellItems);
		nfdResult = NFD_OKAY;
	}
	else if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
		nfdResult = NFD_CANCEL;
	}
	else {
		NFDi_SetError("File dialog box show failed.");
		nfdResult = NFD_ERROR;
	}

end:
	if (fileOpenDialog)
		fileOpenDialog->lpVtbl->Release(fileOpenDialog);

	COMUninit(coResult);

	return nfdResult;
}

nfdresult_t NFD_SaveDialog(const nfdchar_t *filterList, const nfdchar_t *defaultPath, nfdchar_t **outPath) {
	nfdresult_t nfdResult = NFD_ERROR;

	HRESULT coResult = COMInit();
	if (!COMIsInitialized(coResult)) {
		NFDi_SetError("Could not initialize COM.");
		return nfdResult;
	}

	// Create dialog
	IFileSaveDialog *fileSaveDialog;
	HRESULT          result = CoCreateInstance(&CLSID_FileSaveDialog, NULL, CLSCTX_ALL, &IID_IFileSaveDialog, (void **)(&fileSaveDialog));

	if (!SUCCEEDED(result)) {
		fileSaveDialog = NULL;
		NFDi_SetError("Could not create dialog.");
		goto end;
	}

	// Build the filter list
	if (!AddFiltersToDialog(fileSaveDialog, filterList)) {
		goto end;
	}

	// Set the default path
	if (!SetDefaultPath(fileSaveDialog, defaultPath)) {
		goto end;
	}

	// Show the dialog.
	result = fileSaveDialog->lpVtbl->Show(fileSaveDialog, NULL);
	if (SUCCEEDED(result)) {
		// Get the file name
		IShellItem *shellItem;
		result = fileSaveDialog->lpVtbl->GetResult(fileSaveDialog, &shellItem);
		if (!SUCCEEDED(result)) {
			NFDi_SetError("Could not get shell item from dialog.");
			goto end;
		}
		wchar_t *filePath;
		result = shellItem->lpVtbl->GetDisplayName(shellItem, SIGDN_FILESYSPATH, &filePath);
		if (!SUCCEEDED(result)) {
			shellItem->lpVtbl->Release(shellItem);
			NFDi_SetError("Could not get file path for selected.");
			goto end;
		}

		CopyWCharToNFDChar(filePath, outPath);
		CoTaskMemFree(filePath);
		if (!*outPath) {
			/* error is malloc-based, error message would be redundant */
			shellItem->lpVtbl->Release(shellItem);
			goto end;
		}

		nfdResult = NFD_OKAY;
		shellItem->lpVtbl->Release(shellItem);
	}
	else if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
		nfdResult = NFD_CANCEL;
	}
	else {
		NFDi_SetError("File dialog box show failed.");
		nfdResult = NFD_ERROR;
	}

end:
	if (fileSaveDialog)
		fileSaveDialog->lpVtbl->Release(fileSaveDialog);

	COMUninit(coResult);

	return nfdResult;
}

nfdresult_t NFD_PickFolder(const nfdchar_t *defaultPath, nfdchar_t **outPath) {
	nfdresult_t nfdResult = NFD_ERROR;
	DWORD       dwOptions = 0;

	HRESULT coResult = COMInit();
	if (!COMIsInitialized(coResult)) {
		NFDi_SetError("CoInitializeEx failed.");
		return nfdResult;
	}

	// Create dialog
	IFileOpenDialog *fileDialog;
	HRESULT          result = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL, &IID_IFileOpenDialog, (void **)&fileDialog);
	if (!SUCCEEDED(result)) {
		NFDi_SetError("CoCreateInstance for CLSID_FileOpenDialog failed.");
		goto end;
	}

	// Set the default path
	if (SetDefaultPath(fileDialog, defaultPath) != NFD_OKAY) {
		NFDi_SetError("SetDefaultPath failed.");
		goto end;
	}

	// Get the dialogs options
	if (!SUCCEEDED(fileDialog->lpVtbl->GetOptions(fileDialog, &dwOptions))) {
		NFDi_SetError("GetOptions for IFileDialog failed.");
		goto end;
	}

	// Add in FOS_PICKFOLDERS which hides files and only allows selection of folders
	if (!SUCCEEDED(fileDialog->lpVtbl->SetOptions(fileDialog, dwOptions | FOS_PICKFOLDERS))) {
		NFDi_SetError("SetOptions for IFileDialog failed.");
		goto end;
	}

	// Show the dialog to the user
	result = fileDialog->lpVtbl->Show(fileDialog, NULL);
	if (SUCCEEDED(result)) {
		// Get the folder name
		IShellItem *shellItem;

		result = fileDialog->lpVtbl->GetResult(fileDialog, &shellItem);
		if (!SUCCEEDED(result)) {
			NFDi_SetError("Could not get file path for selected.");
			shellItem->lpVtbl->Release(shellItem);
			goto end;
		}

		wchar_t *path = NULL;
		result        = shellItem->lpVtbl->GetDisplayName(shellItem, SIGDN_DESKTOPABSOLUTEPARSING, &path);
		if (!SUCCEEDED(result)) {
			NFDi_SetError("GetDisplayName for IShellItem failed.");
			shellItem->lpVtbl->Release(shellItem);
			goto end;
		}

		CopyWCharToNFDChar(path, outPath);
		CoTaskMemFree(path);
		if (!*outPath) {
			shellItem->lpVtbl->Release(shellItem);
			goto end;
		}

		nfdResult = NFD_OKAY;
		shellItem->lpVtbl->Release(shellItem);
	}
	else if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
		nfdResult = NFD_CANCEL;
	}
	else {
		NFDi_SetError("Show for IFileDialog failed.");
		nfdResult = NFD_ERROR;
	}

end:

	if (fileDialog)
		fileDialog->lpVtbl->Release(fileDialog);

	COMUninit(coResult);

	return nfdResult;
}

#endif

#endif
