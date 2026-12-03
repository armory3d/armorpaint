
#include "iron_lz4.h"

#include "iron_system.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline uint32_t lz4_count_match(const uint8_t *a, const uint8_t *b, const uint8_t *a_limit) {
	const uint8_t *start = a;
	while (a + 8 <= a_limit) {
		uint64_t va;
		uint64_t vb;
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
	while (a < a_limit && *a == *b) {
		++a;
		++b;
	}
	return (uint32_t)(a - start);
}

static uint32_t lz4_emit_seq(uint8_t *dst, uint32_t opos, const uint8_t *src, uint32_t anchor_pos, uint32_t mstart, uint32_t moffset, uint32_t mlen) {
	uint32_t llen  = mstart - anchor_pos;
	uint32_t token = mlen < 19 ? mlen - 4 : 15;

	if (llen >= 15) {
		dst[opos++] = (uint8_t)(0xf0 | token);
		uint32_t l  = llen - 15;
		while (l >= 255) {
			dst[opos++] = 255;
			l -= 255;
		}
		dst[opos++] = (uint8_t)l;
	}
	else {
		dst[opos++] = (uint8_t)((llen << 4) | token);
	}

	if (llen > 0) {
		memcpy(dst + opos, src + anchor_pos, llen);
		opos += llen;
	}

	dst[opos + 0] = (uint8_t)moffset;
	dst[opos + 1] = (uint8_t)(moffset >> 8);
	opos += 2;

	if (mlen >= 19) {
		uint32_t l = mlen - 19;
		while (l >= 255) {
			dst[opos++] = 255;
			l -= 255;
		}
		dst[opos++] = (uint8_t)l;
	}

	return opos;
}

static uint32_t lz4_emit_last_literals(uint8_t *dst, uint32_t opos, const uint8_t *src, uint32_t anchor_pos, uint32_t ilen) {
	uint32_t llen = ilen - anchor_pos;
	if (llen >= 15) {
		dst[opos++] = 0xf0;
		uint32_t l  = llen - 15;
		while (l >= 255) {
			dst[opos++] = 255;
			l -= 255;
		}
		dst[opos++] = (uint8_t)l;
	}
	else {
		dst[opos++] = (uint8_t)(llen << 4);
	}
	if (llen > 0) {
		memcpy(dst + opos, src + anchor_pos, llen);
		opos += llen;
	}
	return opos;
}

static buffer_t *lz4_finish_buffer(uint8_t *dst, uint32_t opos) {
	uint8_t    *trimmed = (uint8_t *)realloc(dst, opos > 0 ? opos : 1);
	u8_array_t *result  = (u8_array_t *)malloc(sizeof(u8_array_t));
	result->buffer      = trimmed != NULL ? trimmed : dst;
	result->length      = opos;
	result->capacity    = opos > 0 ? opos : 1;
	return result;
}

uint32_t lz4_encode_bound(uint32_t size) {
	uint32_t i = size / 255;
	return size > 0x7e000000 ? 0 : size + (i | 0) + 16;
}

buffer_t *lz4_encode(buffer_t *b) {
	const uint8_t *src  = b->buffer;
	uint32_t       ilen = b->length;
	if (ilen >= 0x7e000000) {
		iron_log("LZ4 range error");
		return NULL;
	}

	uint32_t olen       = lz4_encode_bound(ilen);
	uint8_t *dst        = (uint8_t *)malloc(olen);
	uint32_t opos       = 0;
	uint32_t anchor_pos = 0;

	if (ilen >= 13) {
		uint32_t last_match_pos   = ilen - 12;
		uint32_t last_literal_pos = ilen - 5;
		int32_t *hash_table       = (int32_t *)malloc(65536 * sizeof(int32_t));
		for (uint32_t i = 0; i < 65536; ++i) {
			hash_table[i] = -65536;
		}

		uint32_t ipos = 0;
		while (true) {
			uint32_t ref_pos         = 0;
			uint32_t moffset         = 0;
			uint32_t step            = 1;
			uint32_t search_match_nb = 64;

			while (ipos <= last_match_pos) {
				uint32_t seq;
				memcpy(&seq, src + ipos, 4);
				uint32_t hash    = (seq * 2654435761u) >> 16;
				int32_t  ref     = hash_table[hash];
				hash_table[hash] = (int32_t)ipos;
				if (ref >= 0) {
					moffset = ipos - (uint32_t)ref;
					if (moffset > 0 && moffset < 65536) {
						uint32_t ref_seq;
						memcpy(&ref_seq, src + ref, 4);
						if (seq == ref_seq) {
							ref_pos = (uint32_t)ref;
							break;
						}
					}
				}
				ipos += step;
				step = search_match_nb++ >> 6;
			}

			if (ipos > last_match_pos) {
				break;
			}

			uint32_t mstart = ipos;
			while (mstart > anchor_pos && ref_pos > 0 && src[mstart - 1] == src[ref_pos - 1]) {
				--mstart;
				--ref_pos;
			}
			uint32_t mlen = (ipos - mstart) + 4 + lz4_count_match(src + ipos + 4, src + ref_pos + (ipos - mstart) + 4, src + last_literal_pos);
			ipos          = mstart + mlen;

			opos       = lz4_emit_seq(dst, opos, src, anchor_pos, mstart, moffset, mlen);
			anchor_pos = ipos;

			if (ipos <= last_match_pos && ipos >= 2) {
				uint32_t seq2;
				memcpy(&seq2, src + ipos - 2, 4);
				hash_table[(seq2 * 2654435761u) >> 16] = (int32_t)(ipos - 2);
			}
		}

		free(hash_table);
	}

	opos = lz4_emit_last_literals(dst, opos, src, anchor_pos, ilen);
	return lz4_finish_buffer(dst, opos);
}

typedef struct {
	const uint8_t *src;
	uint32_t       last_match;
	uint32_t       last_lit;
	int32_t       *head;
	uint16_t      *chain;
	uint32_t       next_to_insert;
} lz4_hc_t;

static inline uint32_t lz4_hc_repeat_period(const uint8_t *src, uint32_t pos, uint32_t last_lit) {
	uint32_t s0;
	memcpy(&s0, src + pos, 4);
	if (s0 == (uint32_t)src[pos] * 0x01010101u) {
		return 1;
	}
	if (pos + 8 <= last_lit) {
		uint32_t s1;
		memcpy(&s1, src + pos + 4, 4);
		if (s0 == s1) {
			return 4;
		}
	}
	return 0;
}

static void lz4_hc_insert(lz4_hc_t *st, uint32_t upto) {
	if (upto > st->last_match + 1) {
		upto = st->last_match + 1;
	}
	const uint8_t *src = st->src;
	while (st->next_to_insert < upto) {
		uint32_t p = st->next_to_insert;
		uint32_t seq;
		memcpy(&seq, src + p, 4);
		uint32_t h           = (seq * 2654435761u) >> 16;
		int32_t  prev        = st->head[h];
		uint32_t delta       = (prev >= 0 && p - (uint32_t)prev < 65536) ? (p - (uint32_t)prev) : 0;
		st->chain[p & 65535] = (uint16_t)delta;
		st->head[h]          = (int32_t)p;

		uint32_t per = lz4_hc_repeat_period(src, p, st->last_lit);
		if (per != 0) {
			uint32_t r      = 4 + lz4_count_match(src + p + 4, src + p + 4 - per, src + st->last_lit);
			uint32_t margin = per == 1 ? 4 : 8;
			if (r >= margin + 4) {
				uint32_t skip_to = p + r - margin;
				if (skip_to > upto) {
					skip_to = upto;
				}
				st->next_to_insert = skip_to;
				continue;
			}
		}
		++st->next_to_insert;
	}
}

static void lz4_hc_find(lz4_hc_t *st, uint32_t pos, uint32_t *out_len, uint32_t *out_off) {
	const int      max_chain = 512;
	const uint8_t *src       = st->src;
	uint32_t       best_l    = 0;
	uint32_t       best_o    = 0;
	uint32_t       limit     = pos > 65535 ? pos - 65535 : 0;
	uint32_t       seq;
	memcpy(&seq, src + pos, 4);

	uint32_t per = lz4_hc_repeat_period(src, pos, st->last_lit);
	if (per != 0) {
		uint32_t r = 4 + lz4_count_match(src + pos + 4, src + pos + 4 - per, src + st->last_lit);
		if (pos >= per) {
			uint32_t prev_seq;
			memcpy(&prev_seq, src + pos - per, 4);
			if (prev_seq == seq) {
				best_l = r;
				best_o = per;
			}
		}
		if (pos + r < st->last_lit) {
			uint32_t tpos = pos + r - 3;
			lz4_hc_insert(st, pos);
			uint32_t tseq;
			memcpy(&tseq, src + tpos, 4);
			uint32_t th    = (tseq * 2654435761u) >> 16;
			int32_t  tp    = st->head[th];
			int      steps = max_chain;
			while (tp >= 0 && steps-- > 0) {
				uint32_t tref = (uint32_t)tp;
				if (tref >= r - 3) {
					uint32_t ref = tref - (r - 3);
					if (ref < limit) {
						break;
					}
					if (ref < pos && src[ref + best_l] == src[pos + best_l]) {
						uint32_t rtseq;
						memcpy(&rtseq, src + tref, 4);
						if (rtseq == tseq) {
							uint32_t ml = lz4_count_match(src + pos, src + ref, src + st->last_lit);
							if (ml > best_l) {
								best_l = ml;
								best_o = pos - ref;
								if (pos + ml >= st->last_lit) {
									break;
								}
							}
						}
					}
				}
				uint16_t td = st->chain[tref & 65535];
				if (td == 0 || tref < td) {
					break;
				}
				tp = (int32_t)(tref - td);
			}
		}
		if (best_l < r) {
			lz4_hc_insert(st, pos + 1);
			uint32_t h  = (seq * 2654435761u) >> 16;
			int32_t  hp = st->head[h];
			if (hp == (int32_t)pos) {
				uint16_t d = st->chain[pos & 65535];
				hp         = (d != 0 && pos >= d) ? (int32_t)(pos - d) : -1;
			}
			int steps = 16;
			while (hp >= 0 && (uint32_t)hp >= limit && steps-- > 0) {
				uint32_t ref = (uint32_t)hp;
				uint32_t rseq;
				memcpy(&rseq, src + ref, 4);
				if (rseq == seq) {
					uint32_t ml = 4 + lz4_count_match(src + pos + 4, src + ref + 4, src + st->last_lit);
					if (ml > best_l) {
						best_l = ml;
						best_o = pos - ref;
						if (ml >= r) {
							break;
						}
					}
				}
				uint16_t d = st->chain[ref & 65535];
				if (d == 0 || ref < d) {
					break;
				}
				hp = (int32_t)(ref - d);
			}
		}
	}
	else {
		lz4_hc_insert(st, pos + 1);
		uint32_t p     = pos;
		uint16_t d     = st->chain[p & 65535];
		int      steps = max_chain;
		while (d != 0 && steps-- > 0) {
			if (p < d) {
				break;
			}
			p -= d;
			if (p < limit) {
				break;
			}
			if (src[p + best_l] == src[pos + best_l]) {
				uint32_t rseq;
				memcpy(&rseq, src + p, 4);
				if (rseq == seq) {
					uint32_t ml = 4 + lz4_count_match(src + pos + 4, src + p + 4, src + st->last_lit);
					if (ml > best_l) {
						best_l = ml;
						best_o = pos - p;
						if (pos + ml >= st->last_lit) {
							break;
						}
					}
				}
			}
			d = st->chain[p & 65535];
		}
	}
	*out_len = best_l;
	*out_off = best_o;
}

buffer_t *lz4_encode_hc(buffer_t *b) {
	const uint8_t *src  = b->buffer;
	uint32_t       ilen = b->length;
	if (ilen >= 0x7e000000) {
		iron_log("LZ4 range error");
		return NULL;
	}

	uint32_t olen       = lz4_encode_bound(ilen);
	uint8_t *dst        = (uint8_t *)malloc(olen);
	uint32_t opos       = 0;
	uint32_t anchor_pos = 0;

	if (ilen >= 13) {
		int32_t  *head  = (int32_t *)malloc(65536 * sizeof(int32_t));
		uint16_t *chain = (uint16_t *)calloc(65536, sizeof(uint16_t));
		for (uint32_t i = 0; i < 65536; ++i) {
			head[i] = -65536;
		}
		lz4_hc_t st = {
		    .src            = src,
		    .last_match     = ilen - 12,
		    .last_lit       = ilen - 5,
		    .head           = head,
		    .chain          = chain,
		    .next_to_insert = 0,
		};

		uint32_t ipos = 0;
		while (ipos <= st.last_match) {
			uint32_t mlen;
			uint32_t moff;
			lz4_hc_find(&st, ipos, &mlen, &moff);
			if (mlen < 4) {
				++ipos;
				continue;
			}
			uint32_t mstart = ipos;
			while (mstart + 1 <= st.last_match && mstart + mlen < st.last_lit) {
				uint32_t mlen2;
				uint32_t moff2;
				lz4_hc_find(&st, mstart + 1, &mlen2, &moff2);
				if (mlen2 > mlen + (mstart == anchor_pos ? 1u : 0u)) {
					mstart += 1;
					mlen = mlen2;
					moff = moff2;
				}
				else {
					break;
				}
			}
			opos       = lz4_emit_seq(dst, opos, src, anchor_pos, mstart, moff, mlen);
			ipos       = mstart + mlen;
			anchor_pos = ipos;
		}

		free(head);
		free(chain);
	}

	opos = lz4_emit_last_literals(dst, opos, src, anchor_pos, ilen);
	return lz4_finish_buffer(dst, opos);
}

static int32_t lz4_decode_raw(const uint8_t *src, uint32_t ilen, uint8_t *dst, uint32_t olen) {
	uint32_t ipos = 0;
	uint32_t opos = 0;

	while (ipos < ilen) {
		uint32_t token = src[ipos++];

		// Literals
		uint32_t clen = token >> 4;
		if (clen != 0) {
			if (clen == 15) {
				uint32_t l;
				do {
					if (ipos >= ilen) {
						return -1;
					}
					l = src[ipos++];
					clen += l;
				} while (l == 255);
			}
			if (clen > ilen - ipos || clen > olen - opos) {
				return -1;
			}
			memcpy(dst + opos, src + ipos, clen);
			opos += clen;
			ipos += clen;
			if (ipos == ilen) {
				break;
			}
		}
		else if (ipos == ilen) {
			break;
		}

		// Match
		if (ilen - ipos < 2) {
			return -1;
		}
		uint32_t moffset = (uint32_t)src[ipos] | ((uint32_t)src[ipos + 1] << 8);
		if (moffset == 0 || moffset > opos) {
			return -1;
		}
		ipos += 2;

		clen = (token & 0x0f) + 4;
		if (clen == 19) {
			uint32_t l;
			do {
				if (ipos >= ilen) {
					return -1;
				}
				l = src[ipos++];
				clen += l;
			} while (l == 255);
		}
		if (clen > olen - opos) {
			return -1;
		}

		uint32_t mpos = opos - moffset;
		if (moffset >= clen) {
			memcpy(dst + opos, dst + mpos, clen);
		}
		else if (moffset == 1) {
			memset(dst + opos, dst[mpos], clen);
		}
		else {
			uint32_t copied = moffset;
			memcpy(dst + opos, dst + mpos, copied);
			while (copied < clen) {
				uint32_t chunk = clen - copied;
				if (chunk > copied) {
					chunk = copied;
				}
				memcpy(dst + opos + copied, dst + opos, chunk);
				copied += chunk;
			}
		}
		opos += clen;
	}

	return (int32_t)opos;
}

bool lz4_decode_to(buffer_t *b, uint8_t *dst, uint32_t olen) {
	return lz4_decode_raw(b->buffer, b->length, dst, olen) >= 0;
}

int32_t lz4_decode_blocks(const uint8_t *src, uint32_t ilen, uint8_t *dst, uint32_t olen) {
	uint32_t ipos = 0;
	uint32_t opos = 0;
	while (ipos + 4 <= ilen) {
		uint32_t comp_len = (uint32_t)src[ipos] | ((uint32_t)src[ipos + 1] << 8) | ((uint32_t)src[ipos + 2] << 16) | ((uint32_t)src[ipos + 3] << 24);
		ipos += 4;
		if (comp_len == 0 || comp_len > ilen - ipos) {
			return -1;
		}
		int32_t decoded = lz4_decode_raw(src + ipos, comp_len, dst + opos, olen - opos);
		if (decoded < 0) {
			return -1;
		}
		ipos += comp_len;
		opos += (uint32_t)decoded;
	}
	if (ipos != ilen) {
		return -1;
	}
	return (int32_t)opos;
}

buffer_t *lz4_decode(buffer_t *b, uint32_t olen) {
	u8_array_t *obuf = (u8_array_t *)malloc(sizeof(u8_array_t));
	obuf->buffer     = (uint8_t *)malloc(olen > 0 ? olen : 1);
	obuf->length     = olen;
	obuf->capacity   = olen > 0 ? olen : 1;
	if (!lz4_decode_to(b, obuf->buffer, olen)) {
		array_free(obuf);
		free(obuf);
		return NULL;
	}
	return obuf;
}
