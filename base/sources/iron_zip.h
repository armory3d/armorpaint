#pragma once

#include "iron_array.h"
#include <stdbool.h>

int iron_zip_bound(int in_len);
int iron_zip_deflate(void *out, const void *in, int in_len);
int iron_zip_zdeflate(void *out, const void *in, int in_len);
int iron_zip_inflate(void *out, int cap, const void *in, int in_len);
int iron_zip_zinflate(void *out, int cap, const void *in, int in_len);

buffer_t      *iron_inflate(buffer_t *bytes, bool raw);
buffer_t      *iron_deflate(buffer_t *bytes, bool raw);
unsigned char *iron_deflate_raw(unsigned char *data, int data_len, int *out_len, int quality);
