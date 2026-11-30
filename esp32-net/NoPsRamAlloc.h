#pragma once

// 4MB / no-PSRAM target only. Included explicitly by project and bundled
// library sources that still call the PSRAM helpers. Never force this via
// build_opt.h: that would also rewrite the ESP32 core's own ps_malloc()
// definitions and break the link.
#include <stdlib.h>

#if defined(KARADIO32_4M_NOPSRAM)
#define ps_malloc(size) malloc(size)
#define ps_calloc(count, size) calloc(count, size)
#define ps_realloc(ptr, size) realloc(ptr, size)
#endif
