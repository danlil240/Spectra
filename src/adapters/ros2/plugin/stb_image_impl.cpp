// stb_image for the plugin's image displays.  The spectra executable keeps its
// own copy local (cmake/spectra_app_exports.map), so the plugin carries one,
// hidden, which no other module can see or collide with.  Only decoding from
// memory is used.
//
// The C library comes in first: declared inside the hidden region, its
// functions would not resolve from libc.
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC visibility push(hidden)
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#pragma GCC visibility pop
