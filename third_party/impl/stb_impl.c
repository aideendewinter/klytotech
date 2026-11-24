/* stb_image / stb_image_write implementation unit. Allocations go through
 * kly_alloc so the test harness sees leaks in image decoding paths. Only the
 * memory APIs are compiled: the engine reads files itself. */
#include "kly/mem.h"

#define STBI_MALLOC(sz) kly_alloc(sz)
#define STBI_REALLOC(p, sz) kly_realloc(p, sz)
#define STBI_FREE(p) kly_free(p)
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#define STBIW_MALLOC(sz) kly_alloc(sz)
#define STBIW_REALLOC(p, sz) kly_realloc(p, sz)
#define STBIW_FREE(p) kly_free(p)
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
