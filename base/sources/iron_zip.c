
#include "iron_zip.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

static const uint16_t zip_lbase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
};
static const uint8_t zip_lext[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
};
static const uint16_t zip_dbase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577,
};
static const uint8_t zip_dext[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
};
static const uint8_t zip_perm[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static inline int zip_bsr32(uint32_t v) {
#if defined(_MSC_VER)
	unsigned long r;
	_BitScanReverse(&r, v);
	return (int)r;
#elif defined(__GNUC__) || defined(__clang__)
	return 31 - __builtin_clz(v);
#else
	int r = 0;
	while (v >>= 1) {
		++r;
	}
	return r;
#endif
}

static inline uint32_t zip_match_len(const uint8_t *a, const uint8_t *b, const uint8_t *a_end) {
	const uint8_t *start = a;
	while (a + 8 <= a_end) {
		uint64_t va, vb;
		memcpy(&va, a, 8);
		memcpy(&vb, b, 8);
		if (va != vb) {
#if (defined(__GNUC__) || defined(__clang__)) && (!defined(__BYTE_ORDER__) || __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
			return (uint32_t)(a - start) + (uint32_t)(__builtin_ctzll(va ^ vb) >> 3);
#else
			break;
#endif
		}
		a += 8;
		b += 8;
	}
	while (a < a_end && *a == *b) {
		++a;
		++b;
	}
	return (uint32_t)(a - start);
}

static uint32_t zip_adler32(const uint8_t *p, size_t len) {
	uint32_t s1 = 1, s2 = 0;
	while (len > 0) {
		size_t n = len > 5552 ? 5552 : len;
		len -= n;
		while (n >= 16) {
			uint32_t b = 0, w = 0;
			for (int k = 0; k < 16; ++k) {
				uint32_t v = p[k];
				b += v;
				w += (uint32_t)(16 - k) * v;
			}
			s2 += s1 * 16 + w;
			s1 += b;
			p += 16;
			n -= 16;
		}
		while (n-- > 0) {
			s1 += *p++;
			s2 += s1;
		}
		s1 %= 65521;
		s2 %= 65521;
	}
	return (s2 << 16) | s1;
}

// --- Deflate ---

#define ZIP_HASH_BITS 15
#define ZIP_HASH_SIZE (1 << ZIP_HASH_BITS)
#define ZIP_BLK_SIZE  (2 * 65535)
#define ZIP_SEQ_MAX   (ZIP_BLK_SIZE / 2 + 16)

typedef struct {
	int32_t  ht[ZIP_HASH_SIZE];
	uint32_t seq[ZIP_SEQ_MAX];
	uint32_t freq_lit[288];
	uint32_t freq_dist[32];
	uint32_t cw_lit[288]; // low 16: reversed code, bits 16..20: length
	uint32_t cw_dist[32];
	uint8_t  len_lit[288];
	uint8_t  len_dist[32];
} zip_defl_t;

static inline uint32_t zip_rev16(uint32_t v, int n) {
	v = ((v & 0x5555u) << 1) | ((v >> 1) & 0x5555u);
	v = ((v & 0x3333u) << 2) | ((v >> 2) & 0x3333u);
	v = ((v & 0x0f0fu) << 4) | ((v >> 4) & 0x0f0fu);
	v = ((v & 0x00ffu) << 8) | ((v >> 8) & 0x00ffu);
	return v >> (16 - n);
}

static inline int zip_dist_slot(int d, int *ebits, int *extra) {
	if (d <= 4) {
		*ebits = 0;
		*extra = 0;
		return d - 1;
	}
	uint32_t dm  = (uint32_t)(d - 1);
	int      msb = zip_bsr32(dm);
	*ebits       = msb - 1;
	*extra       = (int)(dm & ((1u << (msb - 1)) - 1u));
	return (msb << 1) + (int)((dm >> (msb - 1)) & 1u);
}

static void zip_heap_down(uint32_t *a, int n, int i) {
	uint32_t v = a[i];
	int      c;
	while ((c = i * 2 + 1) < n) {
		if (c + 1 < n && a[c + 1] > a[c]) {
			++c;
		}
		if (v >= a[c]) {
			break;
		}
		a[i] = a[c];
		i    = c;
	}
	a[i] = v;
}

static void zip_build_huff(uint8_t *lens, uint32_t *cw, const uint32_t *freqs, int nsyms, int max_len) {
	uint32_t a[288];
	int      used = 0;
	memset(lens, 0, (size_t)nsyms);
	for (int i = 0; i < nsyms; ++i) {
		if (freqs[i] > 0) {
			a[used++] = (freqs[i] << 9) | (uint32_t)i;
		}
	}
	if (used == 0) {
		return;
	}
	if (used == 1) {
		int s   = (int)(a[0] & 511u);
		lens[s] = 1;
		cw[s]   = 1u << 16;
		return;
	}

	// Heapsort ascending by frequency and record symbol order
	for (int i = used / 2 - 1; i >= 0; --i) {
		zip_heap_down(a, used, i);
	}
	uint16_t sym_order[288];
	for (int i = used - 1; i > 0; --i) {
		uint32_t tmp = a[0];
		a[0]         = a[i];
		a[i]         = tmp;
		zip_heap_down(a, i, 0);
	}
	for (int i = 0; i < used; ++i) {
		sym_order[i] = (uint16_t)(a[i] & 511u);
	}

	// Moffat-Katajainen in-place Huffman tree
	int leaf = 2, root = 0;
	a[0] = (a[0] & ~511u) + (a[1] & ~511u);
	for (int next = 1; next < used - 1; ++next) {
		uint32_t sum = 0;
		for (int k = 0; k < 2; ++k) {
			if (leaf >= used || (root < next && (a[root] & ~511u) < (a[leaf] & ~511u))) {
				sum += a[root] & ~511u;
				a[root++] = (uint32_t)next;
			}
			else {
				sum += a[leaf++] & ~511u;
			}
		}
		a[next] = sum;
	}

	// Convert parent pointers to depths and length counts
	uint32_t lcnt[16] = {0};
	a[used - 2]       = 0;
	for (int i = used - 3; i >= 0; --i) {
		a[i] = a[a[i]] + 1;
	}
	int avail = 1, depth = 0, idx = used - 2;
	while (avail > 0) {
		int internal = 0;
		while (idx >= 0 && (int)a[idx] == depth) {
			++internal;
			--idx;
		}
		int leaves = avail - internal;
		if (depth >= max_len) {
			lcnt[max_len] += (uint32_t)leaves;
		}
		else {
			lcnt[depth] = (uint32_t)leaves;
		}
		avail = internal * 2;
		++depth;
	}

	// Fix Kraft overflow if any codes were clamped to max_len
	int overflow = 0;
	for (int d = 1; d <= max_len; ++d) {
		overflow += (int)lcnt[d] << (max_len - d);
	}
	overflow -= 1 << max_len;
	while (overflow-- > 0) {
		int d = max_len - 1;
		while (lcnt[d] == 0) {
			--d;
		}
		lcnt[d]--;
		lcnt[d + 1] += 2;
		lcnt[max_len]--;
	}

	// Assign lengths (most frequent symbols at end of sym_order get shortest lengths)
	int oi = used - 1;
	for (int d = 1; d <= max_len; ++d) {
		for (uint32_t k = 0; k < lcnt[d]; ++k) {
			lens[sym_order[oi--]] = (uint8_t)d;
		}
	}

	// Generate canonical reversed codewords
	uint32_t next_code[16] = {0};
	uint32_t code          = 0;
	for (int d = 1; d <= max_len; ++d) {
		code         = (code + lcnt[d - 1]) << 1;
		next_code[d] = code;
	}
	for (int i = 0; i < nsyms; ++i) {
		int l = lens[i];
		if (l > 0) {
			cw[i] = ((uint32_t)l << 16) | zip_rev16(next_code[l]++, l);
		}
	}
}

static int zip_precode(const uint8_t *ll, int nlit, const uint8_t *dl, int ndist, uint32_t *pfreq, uint16_t *items) {
	uint8_t all[288 + 32];
	memcpy(all, ll, (size_t)nlit);
	memcpy(all + nlit, dl, (size_t)ndist);
	int total = nlit + ndist;
	int ni    = 0;
	for (int i = 0; i < total;) {
		uint8_t v = all[i];
		int     r = 1;
		while (i + r < total && all[i + r] == v) {
			++r;
		}
		i += r;
		if (v == 0) {
			while (r >= 11) {
				int n = r > 138 ? 138 : r;
				pfreq[18]++;
				items[ni++] = (uint16_t)(18 | ((n - 11) << 5));
				r -= n;
			}
			if (r >= 3) {
				pfreq[17]++;
				items[ni++] = (uint16_t)(17 | ((r - 3) << 5));
				r           = 0;
			}
			while (r-- > 0) {
				pfreq[0]++;
				items[ni++] = 0;
			}
		}
		else {
			pfreq[v]++;
			items[ni++] = v;
			--r;
			while (r >= 3) {
				int n = r > 6 ? 6 : r;
				pfreq[16]++;
				items[ni++] = (uint16_t)(16 | ((n - 3) << 5));
				r -= n;
			}
			while (r-- > 0) {
				pfreq[v]++;
				items[ni++] = v;
			}
		}
	}
	return ni;
}

static inline void zip_put(uint8_t **o, uint64_t *bb, int *bc, uint64_t bits, int n) {
	*bb |= bits << *bc;
	*bc += n;
	if (*bc >= 32) {
		memcpy(*o, bb, 4);
		*o += 4;
		*bb >>= 32;
		*bc -= 32;
	}
}

static inline void zip_flush_bits(uint8_t **o, uint64_t *bb, int *bc) {
	memcpy(*o, bb, 8);
	int bytes = *bc >> 3;
	*o += bytes;
	*bb >>= bytes * 8;
	*bc &= 7;
}

static void zip_flush_block(zip_defl_t *s, uint8_t **dst, uint64_t *pbb, int *pbc, int is_last, const uint8_t *in, int blk_begin, int blk_len, int seq_cnt,
                            const uint8_t lslot[259]) {
	uint8_t *o  = *dst;
	uint64_t bb = *pbb;
	int      bc = *pbc;

	s->freq_lit[256] = 1;
	zip_build_huff(s->len_lit, s->cw_lit, s->freq_lit, 286, 14);
	zip_build_huff(s->len_dist, s->cw_dist, s->freq_dist, 30, 15);

	int nlit = 286;
	while (nlit > 257 && s->len_lit[nlit - 1] == 0) {
		--nlit;
	}
	int ndist = 30;
	while (ndist > 1 && s->len_dist[ndist - 1] == 0) {
		--ndist;
	}
	if (s->len_dist[0] == 0 && ndist == 1) {
		s->len_dist[0] = 1;
		s->cw_dist[0]  = 1u << 16;
	}

	uint32_t pfreq[19] = {0}, pcw[19] = {0};
	uint8_t  plen[19] = {0};
	uint16_t items[288 + 32];
	int      nitems = zip_precode(s->len_lit, nlit, s->len_dist, ndist, pfreq, items);
	zip_build_huff(plen, pcw, pfreq, 19, 7);
	int npre = 19;
	while (npre > 4 && plen[zip_perm[npre - 1]] == 0) {
		--npre;
	}

	// Estimate dynamic block bit cost vs stored block bit cost
	uint64_t dyn_bits = 17 + (uint64_t)npre * 3;
	for (int i = 0; i < 19; ++i) {
		dyn_bits += (uint64_t)pfreq[i] * plen[i];
	}
	dyn_bits += (uint64_t)pfreq[16] * 2 + (uint64_t)pfreq[17] * 3 + (uint64_t)pfreq[18] * 7;
	for (int i = 0; i < 286; ++i) {
		dyn_bits += (uint64_t)s->freq_lit[i] * (s->len_lit[i] + (i >= 257 ? zip_lext[i - 257] : 0));
	}
	for (int i = 0; i < 30; ++i) {
		dyn_bits += (uint64_t)s->freq_dist[i] * (s->len_dist[i] + zip_dext[i]);
	}
	int      nraw     = (blk_len + 65534) / 65535;
	uint64_t raw_bits = (uint64_t)(nraw > 0 ? nraw : 1) * 40 + (uint64_t)blk_len * 8 + 8;

	if (dyn_bits >= raw_bits) {
		const uint8_t *p   = in + blk_begin;
		int            rem = blk_len;
		do {
			int amt = rem > 65535 ? 65535 : rem;
			int fin = is_last && amt == rem;
			zip_put(&o, &bb, &bc, (uint64_t)(fin ? 1 : 0), 3);
			if (bc & 7) {
				bc += 8 - (bc & 7);
			}
			zip_flush_bits(&o, &bb, &bc);
			o[0] = (uint8_t)amt;
			o[1] = (uint8_t)(amt >> 8);
			o[2] = (uint8_t)(~amt);
			o[3] = (uint8_t)((~amt) >> 8);
			o += 4;
			memcpy(o, p, (size_t)amt);
			o += amt;
			p += amt;
			rem -= amt;
		} while (rem > 0);
	}
	else {
		zip_put(&o, &bb, &bc, (uint64_t)((is_last ? 1 : 0) | 4), 3);
		zip_put(&o, &bb, &bc, (uint64_t)(nlit - 257), 5);
		zip_put(&o, &bb, &bc, (uint64_t)(ndist - 1), 5);
		zip_put(&o, &bb, &bc, (uint64_t)(npre - 4), 4);
		for (int i = 0; i < npre; ++i) {
			zip_put(&o, &bb, &bc, plen[zip_perm[i]], 3);
		}
		for (int i = 0; i < nitems; ++i) {
			int sym = items[i] & 31;
			zip_put(&o, &bb, &bc, pcw[sym] & 0xffff, pcw[sym] >> 16);
			if (sym == 16) {
				zip_put(&o, &bb, &bc, items[i] >> 5, 2);
			}
			else if (sym == 17) {
				zip_put(&o, &bb, &bc, items[i] >> 5, 3);
			}
			else if (sym == 18) {
				zip_put(&o, &bb, &bc, items[i] >> 5, 7);
			}
		}
		zip_flush_bits(&o, &bb, &bc);

		const uint32_t *cw_lit  = s->cw_lit;
		const uint32_t *cw_dist = s->cw_dist;
		const uint8_t  *lp      = in + blk_begin;

		for (int i = 0; i < seq_cnt; ++i) {
			uint32_t tok = s->seq[i];
			if ((tok & 0x80000000u) == 0) {
				int n = (int)tok;
				while (n >= 3) {
					uint32_t c0 = cw_lit[lp[0]], c1 = cw_lit[lp[1]], c2 = cw_lit[lp[2]];
					bb |= (uint64_t)(c0 & 0xffff) << bc;
					bc += c0 >> 16;
					bb |= (uint64_t)(c1 & 0xffff) << bc;
					bc += c1 >> 16;
					bb |= (uint64_t)(c2 & 0xffff) << bc;
					bc += c2 >> 16;
					memcpy(o, &bb, 8);
					int bytes = bc >> 3;
					o += bytes;
					bb >>= bytes * 8;
					bc &= 7;
					lp += 3;
					n -= 3;
				}
				while (n-- > 0) {
					uint32_t c0 = cw_lit[*lp++];
					bb |= (uint64_t)(c0 & 0xffff) << bc;
					bc += c0 >> 16;
				}
				memcpy(o, &bb, 8);
				int bytes = bc >> 3;
				o += bytes;
				bb >>= bytes * 8;
				bc &= 7;
			}
			else {
				int      mlen = (int)((tok >> 16) & 0x1ffu);
				int      dist = (int)(tok & 0xffffu);
				int      lc   = lslot[mlen];
				int      debits, dextra;
				int      dc = zip_dist_slot(dist, &debits, &dextra);
				uint32_t lw = cw_lit[257 + lc];
				uint32_t dw = cw_dist[dc];
				bb |= (uint64_t)(lw & 0xffff) << bc;
				bc += lw >> 16;
				bb |= (uint64_t)(mlen - zip_lbase[lc]) << bc;
				bc += zip_lext[lc];
				bb |= (uint64_t)(dw & 0xffff) << bc;
				bc += dw >> 16;
				bb |= (uint64_t)dextra << bc;
				bc += debits;
				memcpy(o, &bb, 8);
				int bytes = bc >> 3;
				o += bytes;
				bb >>= bytes * 8;
				bc &= 7;
				lp += mlen;
			}
		}
		uint32_t eob = cw_lit[256];
		zip_put(&o, &bb, &bc, eob & 0xffff, eob >> 16);
	}

	*dst = o;
	*pbb = bb;
	*pbc = bc;
	memset(s->freq_lit, 0, sizeof(s->freq_lit));
	memset(s->freq_dist, 0, sizeof(s->freq_dist));
}

int iron_zip_bound(int in_len) {
	int blks = 1 + (in_len + 65534) / 65535;
	return in_len + blks * 5 + 32;
}

int iron_zip_deflate(void *out, const void *in_ptr, int in_len) {
	static uint8_t lslot[259];
	if (lslot[258] == 0) {
		for (int lc = 0; lc < 29; ++lc) {
			int hi = lc < 28 ? zip_lbase[lc + 1] - 1 : 258;
			for (int l = zip_lbase[lc]; l <= hi; ++l) {
				lslot[l] = (uint8_t)lc;
			}
		}
	}

	const uint8_t *in = (const uint8_t *)in_ptr;
	uint8_t       *o  = (uint8_t *)out;
	uint64_t       bb = 0;
	int            bc = 0;

	if (in_len <= 0) {
		o[0] = 3; // Final empty fixed block
		o[1] = 0;
		return 2;
	}

	zip_defl_t *s = (zip_defl_t *)malloc(sizeof(zip_defl_t));
	memset(s->ht, -1, sizeof(s->ht));
	memset(s->freq_lit, 0, sizeof(s->freq_lit));
	memset(s->freq_dist, 0, sizeof(s->freq_dist));

	int ip = 0;
	do {
		int blk_begin = ip;
		int blk_end   = ip + ZIP_BLK_SIZE < in_len ? ip + ZIP_BLK_SIZE : in_len;
		int limit     = blk_end - 4;
		int seq_cnt   = 0;
		int lit_run   = 0;
		int miss      = 0;

		while (ip <= limit) {
			uint32_t v;
			memcpy(&v, in + ip, 4);
			uint32_t h   = (v * 2654435761u) >> (32 - ZIP_HASH_BITS);
			int      pos = s->ht[h];
			s->ht[h]     = ip;
			int dist     = ip - pos;

			if (pos >= 0 && dist <= 32768) {
				uint32_t pv;
				memcpy(&pv, in + pos, 4);
				if (pv == v) {
					int max_m = blk_end - ip > 258 ? 258 : blk_end - ip;
					int mlen  = 4 + (int)zip_match_len(in + ip + 4, in + pos + 4, in + ip + max_m);
					if (lit_run > 0) {
						s->seq[seq_cnt++] = (uint32_t)lit_run;
						lit_run           = 0;
					}
					s->seq[seq_cnt++] = 0x80000000u | ((uint32_t)mlen << 16) | (uint32_t)dist;
					s->freq_lit[257 + lslot[mlen]]++;
					int eb, ex;
					s->freq_dist[zip_dist_slot(dist, &eb, &ex)]++;
					ip += mlen;
					miss = 0;
					if (ip <= limit) {
						uint32_t v2;
						memcpy(&v2, in + ip - 2, 4);
						s->ht[(v2 * 2654435761u) >> (32 - ZIP_HASH_BITS)] = ip - 2;
					}
					continue;
				}
			}

			int step = 1 + (miss >> 7);
			if (step > 8) {
				step = 8;
			}
			if (ip + step > blk_end) {
				step = blk_end - ip;
			}
			for (int k = 0; k < step; ++k) {
				s->freq_lit[in[ip + k]]++;
			}
			lit_run += step;
			ip += step;
			miss += step;
		}
		while (ip < blk_end) {
			s->freq_lit[in[ip++]]++;
			lit_run++;
		}
		if (lit_run > 0) {
			s->seq[seq_cnt++] = (uint32_t)lit_run;
		}
		zip_flush_block(s, &o, &bb, &bc, blk_end == in_len, in, blk_begin, blk_end - blk_begin, seq_cnt, lslot);
	} while (ip < in_len);

	if (bc > 0) {
		zip_flush_bits(&o, &bb, &bc);
		if (bc > 0) {
			*o++ = (uint8_t)bb;
		}
	}
	free(s);
	return (int)(o - (uint8_t *)out);
}

int iron_zip_zdeflate(void *out, const void *in, int in_len) {
	uint8_t *o   = (uint8_t *)out;
	o[0]         = 0x78;
	o[1]         = 0x01;
	int      n   = iron_zip_deflate(o + 2, in, in_len);
	uint32_t a   = zip_adler32((const uint8_t *)in, in_len);
	o[2 + n + 0] = (uint8_t)(a >> 24);
	o[2 + n + 1] = (uint8_t)(a >> 16);
	o[2 + n + 2] = (uint8_t)(a >> 8);
	o[2 + n + 3] = (uint8_t)a;
	return n + 6;
}

// --- Inflate ---

#define ZIP_LIT_BITS 10
#define ZIP_LIT_MASK ((1u << ZIP_LIT_BITS) - 1u)
#define ZIP_DST_BITS 8
#define ZIP_DST_MASK ((1u << ZIP_DST_BITS) - 1u)

// Entry layout: bits 0..3 = code_len, bits 4..7 = extra/sub_bits,
// bits 8..10 = flags (SUB/EOB/ERR), bits 16..30 = value (sym/base/sub_off), bit 31 = LIT.
#define ZIP_ENT_LIT 0x80000000u
#define ZIP_ENT_SUB 0x100u
#define ZIP_ENT_EOB 0x200u
#define ZIP_ENT_ERR 0x400u

static int zip_build_decode(uint32_t *tbl, const uint8_t *lens, int nsyms, int tbl_bits, int kind) {
	int      cnt[16] = {0}, off[16] = {0};
	uint16_t sorted[320];
	for (int i = 0; i < nsyms; ++i) {
		cnt[lens[i]]++;
	}
	int max_len = 15;
	while (max_len > 0 && cnt[max_len] == 0) {
		--max_len;
	}
	if (max_len == 0) {
		for (int i = 0; i < (1 << tbl_bits); ++i) {
			tbl[i] = ZIP_ENT_ERR | 1u;
		}
		return 1;
	}

	int left = 1;
	for (int l = 1; l <= max_len; ++l) {
		left = (left << 1) - cnt[l];
		if (left < 0) {
			return 0;
		}
	}
	if (left > 0 && max_len > 1) {
		int total_syms = 0;
		for (int l = 1; l <= max_len; ++l) {
			total_syms += cnt[l];
		}
		if (total_syms > 1) {
			return 0;
		}
	}

	off[1] = 0;
	for (int l = 1; l < 15; ++l) {
		off[l + 1] = off[l] + cnt[l];
	}
	for (int i = 0; i < nsyms; ++i) {
		if (lens[i] > 0) {
			sorted[off[lens[i]]++] = (uint16_t)i;
		}
	}

	int     tbl_size = 1 << tbl_bits;
	uint8_t pfx_max[1024];
	if (max_len > tbl_bits) {
		memset(pfx_max, 0, (size_t)tbl_size);
		uint32_t c = 0;
		for (int l = 1; l <= max_len; ++l) {
			if (l > tbl_bits) {
				for (int k = 0; k < cnt[l]; ++k) {
					uint32_t pfx = zip_rev16(c + (uint32_t)k, l) & (uint32_t)(tbl_size - 1);
					pfx_max[pfx] = (uint8_t)l;
				}
			}
			c = (c + (uint32_t)cnt[l]) << 1;
		}
	}

	memset(tbl, 0, (size_t)tbl_size * sizeof(uint32_t));

	int      sub_end = tbl_size;
	uint32_t code    = 0;
	int      si      = 0;
	for (int l = 1; l <= max_len; ++l) {
		for (int k = 0; k < cnt[l]; ++k) {
			uint32_t sym = sorted[si++];
			uint32_t ent;
			if (kind == 0) {
				ent = (sym << 16) | (uint32_t)l;
			}
			else if (kind == 1) {
				if (sym < 256) {
					ent = ZIP_ENT_LIT | (sym << 16) | (uint32_t)l;
				}
				else if (sym == 256) {
					ent = ZIP_ENT_EOB | (uint32_t)l;
				}
				else if (sym <= 285) {
					ent = ((uint32_t)zip_lbase[sym - 257] << 16) | ((uint32_t)zip_lext[sym - 257] << 4) | (uint32_t)l;
				}
				else {
					ent = ZIP_ENT_ERR | (uint32_t)l;
				}
			}
			else {
				if (sym < 30) {
					ent = ((uint32_t)zip_dbase[sym] << 16) | ((uint32_t)zip_dext[sym] << 4) | (uint32_t)l;
				}
				else {
					ent = ZIP_ENT_ERR | (uint32_t)l;
				}
			}

			uint32_t rev = zip_rev16(code, l);
			if (l <= tbl_bits) {
				int step = 1 << l;
				for (int idx = (int)rev; idx < tbl_size; idx += step) {
					tbl[idx] = ent;
				}
			}
			else {
				uint32_t pfx = rev & (uint32_t)(tbl_size - 1);
				int      sub_off, sub_bits;
				if ((tbl[pfx] & ZIP_ENT_SUB) == 0) {
					sub_bits = pfx_max[pfx] - tbl_bits;
					sub_off  = sub_end;
					sub_end += 1 << sub_bits;
					tbl[pfx] = ZIP_ENT_SUB | ((uint32_t)sub_off << 16) | ((uint32_t)sub_bits << 4) | (uint32_t)tbl_bits;
				}
				else {
					sub_off  = (int)(tbl[pfx] >> 16);
					sub_bits = (int)((tbl[pfx] >> 4) & 15u);
				}
				uint32_t sub_ent = (ent & ~15u) | (uint32_t)(l - tbl_bits);
				int      step    = 1 << (l - tbl_bits);
				int      sub_sz  = 1 << sub_bits;
				for (int idx = (int)(rev >> tbl_bits); idx < sub_sz; idx += step) {
					tbl[sub_off + idx] = sub_ent;
				}
			}
			++code;
		}
		code <<= 1;
	}
	return 1;
}

static inline void zip_refill_safe(const uint8_t **ip, const uint8_t *ie, uint64_t *bb, int *bc) {
	while (*bc <= 56 && *ip < ie) {
		*bb |= (uint64_t)(*(*ip)++) << *bc;
		*bc += 8;
	}
}

static inline uint32_t zip_get_bits(const uint8_t **ip, const uint8_t *ie, uint64_t *bb, int *bc, int n) {
	if (*bc < n) {
		zip_refill_safe(ip, ie, bb, bc);
	}
	uint32_t v = (uint32_t)(*bb & ((1ull << n) - 1ull));
	*bb >>= n;
	*bc -= n;
	return v;
}

int64_t iron_zip_inflate(void *out_ptr, size_t cap, const void *in_ptr, size_t in_len) {
	const uint8_t *ip = (const uint8_t *)in_ptr;
	const uint8_t *ie = ip + in_len;
	uint8_t       *os = (uint8_t *)out_ptr;
	uint8_t       *op = os;
	uint8_t       *oe = os + cap;
	uint64_t       bb = 0;
	int            bc = 0;

	uint32_t lits[1536];
	uint32_t dsts[768];

	for (;;) {
		int is_last = (int)zip_get_bits(&ip, ie, &bb, &bc, 1);
		int btype   = (int)zip_get_bits(&ip, ie, &bb, &bc, 2);

		if (btype == 0) {
			// Stored block
			int drop = bc & 7;
			bb >>= drop;
			bc -= drop;
			ip -= bc >> 3;
			bb = 0;
			bc = 0;
			if (ip + 4 > ie) {
				return -1;
			}
			uint16_t len  = (uint16_t)(ip[0] | (ip[1] << 8));
			uint16_t nlen = (uint16_t)(ip[2] | (ip[3] << 8));
			ip += 4;
			if (len != (uint16_t)~nlen || ip + len > ie) {
				return -1;
			}
			if (op + len > oe) {
				return -2;
			}
			memcpy(op, ip, len);
			ip += len;
			op += len;
			if (is_last) {
				return (int64_t)(op - os);
			}
			continue;
		}
		else if (btype == 1) {
			uint8_t lens[288 + 32];
			memset(lens, 8, 144);
			memset(lens + 144, 9, 112);
			memset(lens + 256, 7, 24);
			memset(lens + 280, 8, 8);
			memset(lens + 288, 5, 32);
			zip_build_decode(lits, lens, 288, ZIP_LIT_BITS, 1);
			zip_build_decode(dsts, lens + 288, 32, ZIP_DST_BITS, 2);
		}
		else if (btype == 2) {
			int     nlit     = 257 + (int)zip_get_bits(&ip, ie, &bb, &bc, 5);
			int     ndist    = 1 + (int)zip_get_bits(&ip, ie, &bb, &bc, 5);
			int     npre     = 4 + (int)zip_get_bits(&ip, ie, &bb, &bc, 4);
			uint8_t plen[19] = {0};
			for (int i = 0; i < npre; ++i) {
				plen[zip_perm[i]] = (uint8_t)zip_get_bits(&ip, ie, &bb, &bc, 3);
			}
			uint32_t ptbl[128];
			if (!zip_build_decode(ptbl, plen, 19, 7, 0)) {
				return -1;
			}
			uint8_t lens[288 + 32];
			int     total = nlit + ndist;
			if (total > 288 + 32) {
				return -1;
			}
			for (int n = 0; n < total;) {
				zip_refill_safe(&ip, ie, &bb, &bc);
				uint32_t pe  = ptbl[bb & 127];
				int      pl  = (int)(pe & 15);
				int      sym = (int)(pe >> 16);
				bb >>= pl;
				bc -= pl;
				if (sym < 16) {
					lens[n++] = (uint8_t)sym;
				}
				else {
					uint8_t val = 0;
					int     rep = 0;
					if (sym == 16) {
						if (n == 0) {
							return -1;
						}
						val = lens[n - 1];
						rep = 3 + (int)zip_get_bits(&ip, ie, &bb, &bc, 2);
					}
					else if (sym == 17) {
						rep = 3 + (int)zip_get_bits(&ip, ie, &bb, &bc, 3);
					}
					else {
						rep = 11 + (int)zip_get_bits(&ip, ie, &bb, &bc, 7);
					}
					if (n + rep > total) {
						return -1;
					}
					memset(lens + n, val, (size_t)rep);
					n += rep;
				}
			}
			if (!zip_build_decode(lits, lens, nlit, ZIP_LIT_BITS, 1) || !zip_build_decode(dsts, lens + nlit, ndist, ZIP_DST_BITS, 2)) {
				return -1;
			}
		}
		else {
			return -1;
		}

		// Fast path: safe to read 8 bytes ahead from ip and wild-copy 16 bytes past op + 258
		const uint8_t *ip_fast = (ie - ip >= 16) ? ie - 16 : ip;
		uint8_t       *op_fast = (oe - op >= 258 + 32) ? oe - (258 + 32) : op;

		while (ip < ip_fast && op < op_fast) {
			uint64_t w;
			memcpy(&w, ip, 8);
			bb |= w << bc;
			ip += (63 - bc) >> 3;
			bc |= 56;

			uint32_t e = lits[bb & ZIP_LIT_MASK];
			if ((int32_t)e < 0) {
				*op++ = (uint8_t)(e >> 16);
				bb >>= e & 15;
				bc -= e & 15;
				e = lits[bb & ZIP_LIT_MASK];
				if ((int32_t)e < 0) {
					*op++ = (uint8_t)(e >> 16);
					bb >>= e & 15;
					bc -= e & 15;
					e = lits[bb & ZIP_LIT_MASK];
					if ((int32_t)e < 0) {
						*op++ = (uint8_t)(e >> 16);
						bb >>= e & 15;
						bc -= e & 15;
						continue;
					}
				}
			}

			if (e & ZIP_ENT_SUB) {
				bb >>= ZIP_LIT_BITS;
				bc -= ZIP_LIT_BITS;
				e = lits[(e >> 16) + (bb & ((1u << ((e >> 4) & 15)) - 1u))];
				if ((int32_t)e < 0) {
					*op++ = (uint8_t)(e >> 16);
					bb >>= e & 15;
					bc -= e & 15;
					continue;
				}
			}
			if (e & (ZIP_ENT_EOB | ZIP_ENT_ERR)) {
				if (e & ZIP_ENT_ERR) {
					return -1;
				}
				bb >>= e & 15;
				bc -= e & 15;
				goto block_done;
			}

			bb >>= e & 15;
			bc -= e & 15;
			int lb  = (int)((e >> 4) & 15);
			int len = (int)(e >> 16) + (int)(bb & ((1u << lb) - 1u));
			bb >>= lb;
			bc -= lb;

			if (bc < 28) {
				memcpy(&w, ip, 8);
				bb |= w << bc;
				ip += (63 - bc) >> 3;
				bc |= 56;
			}
			uint32_t de = dsts[bb & ZIP_DST_MASK];
			if (de & ZIP_ENT_SUB) {
				bb >>= ZIP_DST_BITS;
				bc -= ZIP_DST_BITS;
				de = dsts[(de >> 16) + (bb & ((1u << ((de >> 4) & 15)) - 1u))];
			}
			if (de & ZIP_ENT_ERR) {
				return -1;
			}
			bb >>= de & 15;
			bc -= de & 15;
			int db   = (int)((de >> 4) & 15);
			int dist = (int)(de >> 16) + (int)(bb & ((1u << db) - 1u));
			bb >>= db;
			bc -= db;

			uint8_t *src = op - dist;
			if (src < os) {
				return -1;
			}
			uint8_t *dst = op;
			op += len;
			if (dist >= 16) {
				do {
					memcpy(dst, src, 16);
					dst += 16;
					src += 16;
				} while (dst < op);
			}
			else if (dist >= 8) {
				do {
					memcpy(dst, src, 8);
					dst += 8;
					src += 8;
				} while (dst < op);
			}
			else if (dist == 1) {
				uint64_t fill = (uint64_t)src[0] * 0x0101010101010101ull;
				do {
					memcpy(dst, &fill, 8);
					dst += 8;
				} while (dst < op);
			}
			else {
				do {
					*dst++ = *src++;
				} while (dst < op);
			}
		}

		// Safe tail loop (exact bounds on ip and op)
		for (;;) {
			zip_refill_safe(&ip, ie, &bb, &bc);
			uint32_t e = lits[bb & ZIP_LIT_MASK];
			if (e & ZIP_ENT_SUB) {
				if (bc < ZIP_LIT_BITS) {
					return -1;
				}
				bb >>= ZIP_LIT_BITS;
				bc -= ZIP_LIT_BITS;
				e = lits[(e >> 16) + (bb & ((1u << ((e >> 4) & 15)) - 1u))];
			}
			int cl = (int)(e & 15);
			if (cl == 0 || cl > bc || (e & ZIP_ENT_ERR)) {
				return -1;
			}
			bb >>= cl;
			bc -= cl;
			if ((int32_t)e < 0) {
				if (op >= oe) {
					return -2;
				}
				*op++ = (uint8_t)(e >> 16);
				continue;
			}
			if (e & ZIP_ENT_EOB) {
				break;
			}
			int lb  = (int)((e >> 4) & 15);
			int len = (int)(e >> 16) + (int)zip_get_bits(&ip, ie, &bb, &bc, lb);

			zip_refill_safe(&ip, ie, &bb, &bc);
			uint32_t de = dsts[bb & ZIP_DST_MASK];
			if (de & ZIP_ENT_SUB) {
				if (bc < ZIP_DST_BITS) {
					return -1;
				}
				bb >>= ZIP_DST_BITS;
				bc -= ZIP_DST_BITS;
				de = dsts[(de >> 16) + (bb & ((1u << ((de >> 4) & 15)) - 1u))];
			}
			int dl = (int)(de & 15);
			if ((de & ZIP_ENT_ERR) || dl == 0 || dl > bc) {
				return -1;
			}
			bb >>= dl;
			bc -= dl;
			int db   = (int)((de >> 4) & 15);
			int dist = (int)(de >> 16) + (int)zip_get_bits(&ip, ie, &bb, &bc, db);

			if (dist > op - os) {
				return -1;
			}
			if (op + len > oe) {
				return -2;
			}
			uint8_t *src = op - dist;
			for (int k = 0; k < len; ++k) {
				op[k] = src[k];
			}
			op += len;
		}

	block_done:
		if (is_last) {
			return (int64_t)(op - os);
		}
	}
}

int64_t iron_zip_zinflate(void *out, size_t cap, const void *in_ptr, size_t in_len) {
	const uint8_t *in = (const uint8_t *)in_ptr;
	if (in_len < 6 || (in[0] & 0x0f) != 8 || ((in[0] * 256 + in[1]) % 31) != 0 || (in[1] & 0x20) != 0) {
		return -1;
	}
	int64_t n = iron_zip_inflate(out, cap, in + 2, in_len - 6);
	if (n < 0) {
		return n;
	}
	uint32_t       got = zip_adler32((const uint8_t *)out, (size_t)n);
	const uint8_t *tr  = in + in_len - 4;
	uint32_t       exp = ((uint32_t)tr[0] << 24) | ((uint32_t)tr[1] << 16) | ((uint32_t)tr[2] << 8) | (uint32_t)tr[3];
	return got == exp ? n : -1;
}

buffer_t *iron_inflate(buffer_t *bytes, bool raw) {
	unsigned char *inflated     = NULL;
	size_t         inflated_len = bytes->length * 2;
	if (inflated_len < 64) {
		inflated_len = 64;
	}
	int64_t out_len;
	while (1) {
		inflated = (unsigned char *)realloc(inflated, inflated_len);
		out_len  = raw ? iron_zip_inflate(inflated, inflated_len, bytes->buffer, bytes->length)
		               : iron_zip_zinflate(inflated, inflated_len, bytes->buffer, bytes->length);
		if (out_len == -2) {
			inflated_len *= 2;
			continue;
		}
		if (out_len < 0) {
			out_len = 0;
		}
		break;
	}
	buffer_t *output = (buffer_t *)malloc(sizeof(buffer_t));
	output->buffer   = inflated;
	output->length   = (size_t)out_len;
	output->capacity = inflated_len;
	return output;
}

buffer_t *iron_deflate(buffer_t *bytes, bool raw) {
	int       bound    = iron_zip_bound((int)bytes->length);
	void     *deflated = malloc((size_t)bound);
	int       out_len  = raw ? iron_zip_deflate(deflated, bytes->buffer, (int)bytes->length) : iron_zip_zdeflate(deflated, bytes->buffer, (int)bytes->length);
	buffer_t *output   = (buffer_t *)malloc(sizeof(buffer_t));
	output->buffer     = deflated;
	output->length     = (uint32_t)out_len;
	output->capacity   = (uint32_t)bound;
	return output;
}

unsigned char *iron_deflate_raw(unsigned char *data, int data_len, int *out_len, int quality) {
	(void)quality;
	void *deflated = malloc((size_t)iron_zip_bound(data_len));
	*out_len       = iron_zip_zdeflate(deflated, data, data_len);
	return (unsigned char *)deflated;
}
