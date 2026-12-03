#pragma once

#include "iron_array.h"
#include "iron_global.h"

void iron_mp4_begin(char *path, i32 w, i32 h);
void iron_mp4_end();
void iron_mp4_encode(buffer_t *pixels, f64 time);
