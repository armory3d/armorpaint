
#include "iron_json.h"
#include "iron_armpack.h"
#include "iron_string.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef IRON_WASM
#define PTR_SIZE 4
#else
#define PTR_SIZE 8
#endif

enum {
	JT_OBJ = 1,
	JT_ARR,
	JT_STR,
	JT_BOOL,
	JT_NULL,
	JT_INT,
	JT_FLOAT
};

typedef struct {
	uint32_t start;
	uint32_t end;  // byte end for STR/primitives, next token index for OBJ/ARR
	uint32_t size; // pair count for OBJ, element count for ARR
	uint8_t  type;
} jtok_t;

typedef struct {
	jtok_t  *toks;
	uint32_t count;
	uint32_t cap;
	jtok_t   inline_toks[256];
} jtok_buf_t;

static const char *source;
static jtok_t     *toks;
static uint32_t    ti;

static inline uint32_t pad(uint32_t di, uint32_t n) {
	return (n - (di % n)) % n;
}

static inline const char *skip_ws(const char *p) {
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
		p++;
	}
	return p;
}

static inline bool is_delim(char c) {
	return c == '\0' || c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' || c == ']' || c == '}';
}

static const char *scan_string(const char *p) {
	for (p++; *p != '\0'; p++) {
		if (*p == '"') {
			return p + 1;
		}
		if (*p == '\\' && *++p == '\0') {
			return NULL;
		}
	}
	return NULL;
}

static const char *scan_digits(const char *p) {
	if (*p < '0' || *p > '9') {
		return NULL;
	}
	while (*p >= '0' && *p <= '9') {
		p++;
	}
	return p;
}

static int64_t parse_i64(const char *p) {
	bool neg = *p == '-';
	if (neg) {
		p++;
	}
	uint64_t v = 0;
	while (*p >= '0' && *p <= '9') {
		v = v * 10 + (uint64_t)(*p - '0');
		p++;
	}
	return neg ? -(int64_t)v : (int64_t)v;
}

static int hex4(const char *s) {
	int v = 0;
	for (int i = 0; i < 4; ++i) {
		unsigned char c = (unsigned char)s[i];
		int           d = (c >= '0' && c <= '9') ? (c - '0') : ((c | 32) >= 'a' && (c | 32) <= 'f') ? ((c | 32) - 'a' + 10) : -1;
		if (d < 0) {
			return -1;
		}
		v = (v << 4) | d;
	}
	return v;
}

// Decodes escapes of a json string into out (or only measures it when out is NULL)
// The result is never longer than the source
static uint32_t json_unescape(const char *str, uint32_t len, char *out) {
	if (memchr(str, '\\', len) == NULL) {
		if (out != NULL) {
			memcpy(out, str, len);
		}
		return len;
	}
	static const char esc_in[]  = "ntrbf\"\\/";
	static const char esc_out[] = "\n\t\r\b\f\"\\/";
	uint32_t          n         = 0;
	for (uint32_t i = 0; i < len; ++i) {
		char c = str[i];
		if (c == '\\' && i + 1 < len) {
			char e = str[++i];
			if (e == 'u' && i + 4 < len) {
				int hi = hex4(str + i + 1);
				if (hi >= 0) {
					uint32_t cp = (uint32_t)hi;
					i += 4;
					if (cp >= 0xd800 && cp < 0xdc00 && i + 6 < len && str[i + 1] == '\\' && str[i + 2] == 'u') {
						int lo = hex4(str + i + 3);
						if (lo >= 0xdc00 && lo < 0xe000) {
							cp = 0x10000 + ((cp - 0xd800) << 10) + ((uint32_t)lo - 0xdc00);
							i += 6;
						}
					}
					char     u[4];
					uint32_t l = 0;
					if (cp < 0x80) {
						u[l++] = (char)cp;
					}
					else if (cp < 0x800) {
						u[l++] = (char)(0xc0 | (cp >> 6));
						u[l++] = (char)(0x80 | (cp & 0x3f));
					}
					else if (cp < 0x10000) {
						u[l++] = (char)(0xe0 | (cp >> 12));
						u[l++] = (char)(0x80 | ((cp >> 6) & 0x3f));
						u[l++] = (char)(0x80 | (cp & 0x3f));
					}
					else {
						u[l++] = (char)(0xf0 | (cp >> 18));
						u[l++] = (char)(0x80 | ((cp >> 12) & 0x3f));
						u[l++] = (char)(0x80 | ((cp >> 6) & 0x3f));
						u[l++] = (char)(0x80 | (cp & 0x3f));
					}
					if (out != NULL) {
						memcpy(out + n, u, l);
					}
					n += l;
					continue;
				}
			}
			const char *m = e != '\0' ? strchr(esc_in, e) : NULL;
			if (m != NULL) {
				c = esc_out[m - esc_in];
			}
			else {
				// Not a json escape, keep the backslash (raw windows paths)
				if (out != NULL) {
					out[n] = c;
				}
				n++;
				c = e;
			}
		}
		if (out != NULL) {
			out[n] = c;
		}
		n++;
	}
	return n;
}

static char *json_unescape_copy(const char *str, uint32_t len) {
	char *r = string_alloc(len + 1);
	json_unescape(str, len, r);
	return r;
}

// --- Single-pass JSON tokenizer ---

static uint32_t jtok_push(jtok_buf_t *b, uint8_t type, uint32_t start, uint32_t end) {
	if (b->count == b->cap) {
		uint32_t ncap = b->cap * 2;
		jtok_t  *nt   = b->toks == b->inline_toks ? malloc(ncap * sizeof(jtok_t)) : realloc(b->toks, ncap * sizeof(jtok_t));
		if (b->toks == b->inline_toks) {
			memcpy(nt, b->inline_toks, b->count * sizeof(jtok_t));
		}
		b->toks = nt;
		b->cap  = ncap;
	}
	uint32_t idx = b->count++;
	b->toks[idx] = (jtok_t){start, end, 0, type};
	return idx;
}

static bool jtok_val(jtok_buf_t *b, const char *s, const char **pp, int depth) {
	if (depth > 128) {
		return false;
	}
	const char *p = skip_ws(*pp);
	if (*p == '{' || *p == '[') {
		bool     is_obj = *p == '{';
		char     close  = is_obj ? '}' : ']';
		uint32_t idx    = jtok_push(b, is_obj ? JT_OBJ : JT_ARR, (uint32_t)(p - s), 0);
		p               = skip_ws(p + 1);
		if (*p == close) {
			b->toks[idx].end = b->count;
			*pp              = p + 1;
			return true;
		}
		uint32_t n = 0;
		for (;;) {
			if (is_obj) {
				if (*p != '"') {
					return false;
				}
				const char *ke = scan_string(p);
				if (ke == NULL) {
					return false;
				}
				jtok_push(b, JT_STR, (uint32_t)(p + 1 - s), (uint32_t)(ke - 1 - s));
				p = skip_ws(ke);
				if (*p != ':') {
					return false;
				}
				p = skip_ws(p + 1);
			}
			if (!jtok_val(b, s, &p, depth + 1)) {
				return false;
			}
			n++;
			p = skip_ws(p);
			if (*p == close) {
				b->toks[idx].size = n;
				b->toks[idx].end  = b->count;
				*pp               = p + 1;
				return true;
			}
			if (*p != ',') {
				return false;
			}
			p = skip_ws(p + 1);
		}
	}
	if (*p == '"') {
		const char *e = scan_string(p);
		if (e == NULL) {
			return false;
		}
		jtok_push(b, JT_STR, (uint32_t)(p + 1 - s), (uint32_t)(e - 1 - s));
		*pp = e;
		return true;
	}
	const char *start = p;
	if (*p == '-' || (*p >= '0' && *p <= '9')) {
		bool is_float = false;
		p             = scan_digits(*p == '-' ? p + 1 : p);
		if (p != NULL && *p == '.') {
			is_float = true;
			p        = scan_digits(p + 1);
		}
		if (p != NULL && (*p == 'e' || *p == 'E')) {
			is_float = true;
			p++;
			if (*p == '+' || *p == '-') {
				p++;
			}
			p = scan_digits(p);
		}
		if (p == NULL || !is_delim(*p)) {
			return false;
		}
		jtok_push(b, is_float ? JT_FLOAT : JT_INT, (uint32_t)(start - s), (uint32_t)(p - s));
		*pp = p;
		return true;
	}
	if ((*p == 't' && strncmp(p, "true", 4) == 0 && is_delim(p[4])) || (*p == 'f' && strncmp(p, "false", 5) == 0 && is_delim(p[5])) ||
	    (*p == 'n' && strncmp(p, "null", 4) == 0 && is_delim(p[4]))) {
		uint32_t l = *p == 'f' ? 5 : 4;
		jtok_push(b, *p == 'n' ? JT_NULL : JT_BOOL, (uint32_t)(start - s), (uint32_t)(start + l - s));
		*pp = p + l;
		return true;
	}
	return false;
}

static void jtok_free(jtok_buf_t *b) {
	if (b->toks != b->inline_toks) {
		free(b->toks);
	}
}

static bool jtok_parse(jtok_buf_t *b, const char *s) {
	b->toks  = b->inline_toks;
	b->count = 0;
	b->cap   = 256;
	if (s == NULL) {
		return false;
	}
	const char *p = skip_ws(s);
	if (*p == '\0' || !jtok_val(b, s, &p, 0) || *skip_ws(p) != '\0') {
		jtok_free(b);
		return false;
	}
	source = s;
	toks   = b->toks;
	ti     = 0;
	return true;
}

// --- json_parse (direct to C struct layout) ---

static uint8_t *decoded;
static uint32_t wi;
static uint32_t bottom;
static uint32_t jp_extra;

static inline void store_u8(uint8_t u8) {
	decoded[wi++] = u8;
}

static inline void store_u32(uint32_t u32) {
	wi += pad(wi, 4);
	*(uint32_t *)(decoded + wi) = u32;
	wi += 4;
}

static inline void store_size(size_t s) {
	wi += pad(wi, sizeof(size_t));
	*(size_t *)(decoded + wi) = s;
	wi += sizeof(size_t);
}

static inline void store_f32(float f32) {
	wi += pad(wi, 4);
	*(float *)(decoded + wi) = f32;
	wi += 4;
}

static inline void store_ptr_abs(void *ptr) {
	wi += pad(wi, PTR_SIZE);
	*(uintptr_t *)(decoded + wi) = (uintptr_t)ptr;
	wi += PTR_SIZE;
}

static inline void store_ptr(uint32_t ptr) {
	store_ptr_abs(decoded + ptr);
}

static uint32_t jp_traverse(uint32_t cur_wi, bool count_extra) {
	jtok_t t = toks[ti++];
	if (t.type == JT_OBJ) {
		uint32_t p0 = pad(cur_wi, PTR_SIZE);
		uint32_t sz = 0;
		for (uint32_t i = 0; i < t.size; ++i) {
			ti++; // skip key
			sz += jp_traverse(cur_wi + p0 + sz, count_extra);
		}
		return p0 + sz;
	}
	if (t.type == JT_ARR) {
		if (!count_extra) {
			ti = t.end;
		}
		else {
			jp_extra += PTR_SIZE + 2 * sizeof(size_t); // Header of the array struct: buffer, length, capacity
			if (t.size > 0) {
				uint8_t et = toks[ti].type;
				if (et == JT_OBJ) {
					uint32_t max_osz = 0;
					for (uint32_t i = 0; i < t.size; ++i) {
						uint32_t osz = jp_traverse(0, true);
						osz += pad(osz, PTR_SIZE);
						if (osz > max_osz) {
							max_osz = osz;
						}
					}
					jp_extra += t.size * (PTR_SIZE + max_osz);
				}
				else if (et == JT_STR) {
					uint32_t sb = 0;
					for (uint32_t i = 0; i < t.size; ++i) {
						jtok_t e = toks[ti];
						if (e.type == JT_STR) {
							sb += (e.end - e.start) + 1;
							ti++;
						}
						else {
							ti = e.type <= JT_ARR ? e.end : ti + 1;
						}
					}
					jp_extra += t.size * PTR_SIZE + sb + pad(sb, PTR_SIZE);
				}
				else {
					uint32_t eb = 0;
					for (uint32_t i = 0; i < t.size; ++i) {
						eb += jp_traverse(eb, true);
					}
					if ((et == JT_ARR || et == JT_NULL) && eb < t.size * PTR_SIZE) {
						eb = t.size * PTR_SIZE;
					}
					jp_extra += eb + pad(eb, PTR_SIZE);
				}
			}
		}
		return pad(cur_wi, PTR_SIZE) + PTR_SIZE;
	}
	if (t.type == JT_STR && count_extra) {
		uint32_t sl = (t.end - t.start) + 1;
		jp_extra += sl + pad(sl, PTR_SIZE);
	}
	if (t.type == JT_BOOL) {
		return 1;
	}
	if (t.type == JT_INT || t.type == JT_FLOAT) {
		return pad(cur_wi, 4) + 4;
	}
	return pad(cur_wi, PTR_SIZE) + PTR_SIZE;
}

static void jp_write() {
	jtok_t t = toks[ti++];
	if (t.type == JT_OBJ) {
		wi += pad(wi, PTR_SIZE);
		for (uint32_t i = 0; i < t.size; ++i) {
			ti++; // skip key
			jp_write();
		}
	}
	else if (t.type == JT_ARR) {
		store_ptr(bottom);
		uint32_t saved_wi = wi;
		wi                = bottom;
		store_ptr(bottom + PTR_SIZE + 2 * sizeof(size_t));
		store_size(t.size);
		store_size(0); // Capacity = 0 -> do not free on first realloc
		bottom = wi;

		if (t.size > 0) {
			uint8_t et = toks[ti].type;
			if (et == JT_OBJ) {
				uint32_t saved_ti = ti;
				uint32_t size     = jp_traverse(0, false);
				ti                = saved_ti;
				size += pad(size, PTR_SIZE);
				for (uint32_t i = 0; i < t.size; ++i) {
					store_ptr(bottom + t.size * PTR_SIZE + i * size);
				}
				bottom = wi + t.size * size;
				for (uint32_t i = 0; i < t.size; ++i) {
					wi += pad(wi, PTR_SIZE);
					jp_write();
				}
			}
			else if (et == JT_STR) {
				uint32_t saved_ti = ti;
				uint32_t slen     = 0;
				for (uint32_t i = 0; i < t.size; ++i) {
					jtok_t e = toks[ti];
					if (e.type == JT_STR) {
						store_ptr(bottom + t.size * PTR_SIZE + slen);
						slen += json_unescape(source + e.start, e.end - e.start, NULL) + 1;
						ti++;
					}
					else {
						store_ptr_abs(NULL);
						ti = e.type <= JT_ARR ? e.end : ti + 1;
					}
				}
				ti = saved_ti;
				for (uint32_t i = 0; i < t.size; ++i) {
					jtok_t e = toks[ti];
					if (e.type == JT_STR) {
						wi += json_unescape(source + e.start, e.end - e.start, (char *)decoded + wi);
						store_u8('\0');
						ti++;
					}
					else {
						ti = e.type <= JT_ARR ? e.end : ti + 1;
					}
				}
				bottom = wi + pad(wi, PTR_SIZE);
			}
			else {
				if (et == JT_ARR || et == JT_NULL) {
					bottom = wi + t.size * PTR_SIZE;
				}
				for (uint32_t i = 0; i < t.size; ++i) {
					jp_write();
				}
				if (et != JT_ARR && et != JT_NULL) {
					bottom = wi + pad(wi, PTR_SIZE);
				}
			}
		}
		wi = saved_wi;
	}
	else if (t.type == JT_STR) {
		store_ptr(bottom);
		uint32_t saved_wi = wi;
		wi                = bottom;
		wi += json_unescape(source + t.start, t.end - t.start, (char *)decoded + wi);
		store_u8('\0');
		bottom = wi + pad(wi, PTR_SIZE);
		wi     = saved_wi;
	}
	else if (t.type == JT_BOOL) {
		store_u8(source[t.start] == 't' ? 1 : 0);
	}
	else if (t.type == JT_NULL) {
		store_ptr_abs(NULL);
	}
	else if (t.type == JT_FLOAT) {
		store_f32(strtof(source + t.start, NULL));
	}
	else {
		store_u32((uint32_t)parse_i64(source + t.start));
	}
}

void *json_parse(char *s) {
	jtok_buf_t b;
	if (!jtok_parse(&b, s)) {
		return calloc(1, 64);
	}
	jp_extra      = 0;
	uint32_t root = jp_traverse(0, true);
	root += pad(root, PTR_SIZE);
	uint32_t total = root + jp_extra;
	decoded        = calloc(1, total > 0 ? total : 64);
	wi             = 0;
	bottom         = root;
	ti             = 0;
	jp_write();
	jtok_free(&b);
	return decoded;
}

// --- json_parse_to_map (dotted paths, arrays skipped) ---

static void map_write(any_map_t *m, char *prefix) {
	jtok_t t = toks[ti++];
	for (uint32_t i = 0; i < t.size; ++i) {
		jtok_t tk  = toks[ti++];
		char  *key = json_unescape_copy(source + tk.start, tk.end - tk.start);
		if (prefix != NULL) {
			char *full = string("%s.%s", prefix, key);
			free(key);
			key = full;
		}
		jtok_t v = toks[ti];
		if (v.type == JT_OBJ) {
			map_write(m, key);
			free(key);
		}
		else if (v.type == JT_ARR) {
			free(key);
			ti = v.end;
		}
		else {
			ti++;
			uint32_t len = v.end - v.start;
			char    *val = v.type == JT_STR ? json_unescape_copy(source + v.start, len) : string_alloc(len + 1);
			if (v.type != JT_STR) {
				memcpy(val, source + v.start, len);
			}
			any_map_set(m, key, val);
		}
	}
}

any_map_t *json_parse_to_map(char *s) {
	any_map_t *m = any_map_create();
	jtok_buf_t b;
	if (jtok_parse(&b, s)) {
		if (toks[0].type == JT_OBJ) {
			map_write(m, NULL);
		}
		jtok_free(&b);
	}
	return m;
}

// --- json_escape & json_encode ---

static buffer_t encoded;
static int      object_nest = 0;
static int      object_keys[16];
static int      array_nest = -1;
static int      array_length[16];

static inline void enc(char *s) {
	string_buffer_append(&encoded, s);
}

void json_escape_to(buffer_t *sb, char *s) {
	if (s == NULL) {
		return;
	}
	static const char hex[] = "0123456789abcdef";
	char              chunk[256];
	int               n = 0;
	for (; *s != '\0'; ++s) {
		unsigned char c = (unsigned char)*s;
		if (n > (int)sizeof(chunk) - 8) {
			chunk[n] = '\0';
			string_buffer_append(sb, chunk);
			n = 0;
		}
		if (c >= 0x20 && c != '"' && c != '\\') {
			chunk[n++] = (char)c;
		}
		else if (c == '"' || c == '\\' || c == '\n' || c == '\t' || c == '\r') {
			chunk[n++] = '\\';
			chunk[n++] = c == '\n' ? 'n' : c == '\t' ? 't' : c == '\r' ? 'r' : (char)c;
		}
		else {
			chunk[n++] = '\\';
			chunk[n++] = 'u';
			chunk[n++] = '0';
			chunk[n++] = '0';
			chunk[n++] = hex[c >> 4];
			chunk[n++] = hex[c & 15];
		}
	}
	chunk[n] = '\0';
	string_buffer_append(sb, chunk);
}

char *json_escape(char *s) {
	buffer_t sb;
	string_buffer_init(&sb);
	json_escape_to(&sb, s);
	char *r = string_copy(string_buffer_get(&sb));
	string_buffer_free(&sb);
	return r;
}

static void json_encode_key(char *k) {
	if (object_keys[object_nest] > 0) {
		enc(",");
	}
	enc("\"");
	json_escape_to(&encoded, k);
	enc("\":");
	object_keys[object_nest]++;
}

static void json_encode_string_value(char *v) {
	enc("\"");
	json_escape_to(&encoded, v);
	enc("\"");
}

void json_encode_begin() {
	if (encoded.buffer == NULL) {
		string_buffer_init(&encoded);
	}
	string_buffer_reset(&encoded);
	enc("{");
	object_nest    = 0;
	object_keys[0] = 0;
	array_nest     = -1;
}

char *json_encode_end() {
	enc("}");
	return string_copy(string_buffer_get(&encoded));
}

void json_encode_null(char *k) {
	json_encode_key(k);
	enc("null");
}

void json_encode_string(char *k, char *v) {
	json_encode_key(k);
	json_encode_string_value(v);
}

void json_encode_string_array(char *k, string_array_t *a) {
	if (a == NULL) {
		json_encode_null(k);
		return;
	}
	json_encode_begin_array(k);
	for (uint32_t i = 0; i < a->length; ++i) {
		if (i > 0) {
			enc(",");
		}
		json_encode_string_value(a->buffer[i]);
	}
	json_encode_end_array();
}

void json_encode_f32(char *k, float f) {
	json_encode_key(k);
	enc(f32_to_string_with_zeros(f));
}

void json_encode_i32(char *k, int i) {
	json_encode_key(k);
	enc(i32_to_string(i));
}

void json_encode_f32_array(char *k, f32_array_t *a) {
	if (a == NULL) {
		json_encode_null(k);
		return;
	}
	json_encode_begin_array(k);
	for (uint32_t i = 0; i < a->length; ++i) {
		if (i > 0) {
			enc(",");
		}
		enc(f32_to_string_with_zeros(a->buffer[i]));
	}
	json_encode_end_array();
}

void json_encode_i32_array(char *k, i32_array_t *a) {
	if (a == NULL) {
		json_encode_null(k);
		return;
	}
	json_encode_begin_array(k);
	for (uint32_t i = 0; i < a->length; ++i) {
		if (i > 0) {
			enc(",");
		}
		enc(i32_to_string(a->buffer[i]));
	}
	json_encode_end_array();
}

void json_encode_bool(char *k, bool b) {
	json_encode_key(k);
	enc(b ? "true" : "false");
}

void json_encode_begin_array(char *k) {
	array_nest++;
	array_length[array_nest] = 0;
	json_encode_key(k);
	enc("[");
}

void json_encode_end_array() {
	array_nest--;
	enc("]");
}

void json_encode_begin_object() {
	if (array_nest > -1) {
		if (array_length[array_nest] > 0) {
			enc(",");
		}
		array_length[array_nest]++;
	}
	object_nest++;
	object_keys[object_nest] = 0;
	enc("{");
}

void json_encode_begin_object_key(char *k) {
	json_encode_key(k);
	object_nest++;
	object_keys[object_nest] = 0;
	enc("{");
}

void json_encode_end_object() {
	object_nest--;
	enc("}");
}

void json_encode_map(any_map_t *m) {
	any_array_t *keys = map_keys(m);
	for (uint32_t i = 0; i < keys->length; i++) {
		json_encode_string(keys->buffer[i], any_map_get(m, keys->buffer[i]));
	}
	array_free(keys);
	free(keys);
}

// --- json_encode_to_armpack ---

static uint8_t jenc_forced;

static void jenc_write_str(const char *str, uint32_t len) {
	char     tmp[256];
	char    *s = (char *)str;
	uint32_t n = len;
	if (memchr(str, '\\', len) != NULL) {
		s = len <= sizeof(tmp) ? tmp : malloc(len);
		n = json_unescape(str, len, s);
	}
	armpack_write_u8(0xdb);
	armpack_write_u32(n);
	for (uint32_t i = 0; i < n; ++i) {
		armpack_write_u8((uint8_t)s[i]);
	}
	if (s != str && s != tmp) {
		free(s);
	}
}

static uint8_t jenc_array_type(uint32_t count) {
	uint8_t first = toks[ti].type;
	if (first != JT_FLOAT && first != JT_INT) {
		return 0;
	}
	for (uint32_t i = 1; i < count; ++i) {
		if (toks[ti + i].type != first) {
			return 0;
		}
	}
	return first == JT_FLOAT ? 0xca : 0xd2;
}

static void jenc_val() {
	jtok_t t = toks[ti++];
	if (t.type == JT_OBJ) {
		static const char *const suf[] = {"[f32]", "[i32]", "[i16]", "[u8]"};
		static const uint8_t     tag[] = {0xca, 0xd2, 0xd1, 0xc4};
		jenc_forced                    = 0;
		armpack_write_u8(0xdf);
		armpack_write_i32((int32_t)t.size);
		for (uint32_t i = 0; i < t.size; ++i) {
			jtok_t      key        = toks[ti++];
			const char *ks         = source + key.start;
			uint32_t    key_len    = key.end - key.start;
			uint8_t     forced     = 0;
			uint32_t    actual_len = key_len;
			if (key_len >= 4 && ks[key_len - 1] == ']') {
				for (int j = 0; j < 4; ++j) {
					uint32_t sl = j == 3 ? 4 : 5;
					if (key_len >= sl && memcmp(ks + key_len - sl, suf[j], sl) == 0) {
						forced     = tag[j];
						actual_len = key_len - sl;
						break;
					}
				}
			}
			jenc_write_str(ks, actual_len);
			jenc_forced = forced;
			jenc_val();
			jenc_forced = 0;
		}
		return;
	}
	if (t.type == JT_ARR) {
		uint8_t forced = jenc_forced;
		jenc_forced    = 0;
		armpack_write_u8(0xdd);
		armpack_write_u32(t.size);
		if (t.size == 0) {
			return;
		}
		uint8_t et = forced != 0 ? forced : jenc_array_type(t.size);
		if (et == 0xca) {
			armpack_write_u8(0xca);
			for (uint32_t i = 0; i < t.size; ++i) {
				armpack_write_f32(strtof(source + toks[ti++].start, NULL));
			}
		}
		else if (et != 0) {
			armpack_write_u8(et);
			for (uint32_t i = 0; i < t.size; ++i) {
				int64_t v = parse_i64(source + toks[ti++].start);
				if (et == 0xd2) {
					armpack_write_i32((int32_t)v);
				}
				else if (et == 0xd1) {
					armpack_write_i16((int16_t)v);
				}
				else {
					armpack_write_u8((uint8_t)v);
				}
			}
		}
		else {
			for (uint32_t i = 0; i < t.size; ++i) {
				jenc_val();
			}
		}
		return;
	}
	jenc_forced = 0;
	if (t.type == JT_STR) {
		jenc_write_str(source + t.start, t.end - t.start);
	}
	else if (t.type == JT_BOOL) {
		armpack_write_u8(source[t.start] == 't' ? 0xc3 : 0xc2);
	}
	else if (t.type == JT_NULL) {
		armpack_write_u8(0xc0);
	}
	else if (t.type == JT_FLOAT) {
		armpack_write_u8(0xca);
		armpack_write_f32(strtof(source + t.start, NULL));
	}
	else {
		armpack_write_u8(0xd2);
		armpack_write_i32((int32_t)parse_i64(source + t.start));
	}
}

buffer_t *json_encode_to_armpack(char *json) {
	jtok_buf_t b;
	if (!jtok_parse(&b, json)) {
		return NULL;
	}
	size_t   max_size = strlen(json) * 3 + 64;
	uint8_t *buf      = malloc(max_size);
	jenc_forced       = 0;
	armpack_encode_start(buf);
	jenc_val();
	size_t size = armpack_encode_end();
	jtok_free(&b);

	buffer_t *out = buffer_create(size);
	memcpy(out->buffer, buf, size);
	free(buf);
	return out;
}
