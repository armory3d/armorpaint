#pragma once

#include <stdbool.h>
#include <stdint.h>

uint8_t *iron_image_load(const uint8_t *data, int len, int *w, int *h, int *comp);
float   *iron_image_loadf(const uint8_t *data, int len, int *w, int *h, int *comp);
bool     iron_image_info(const uint8_t *data, int len, int *w, int *h, int *comp);
bool     iron_image_is_hdr(const uint8_t *data, int len);
