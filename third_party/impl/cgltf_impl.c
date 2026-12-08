/* cgltf implementation unit. The engine passes its allocators through
 * cgltf_options, so nothing here needs configuring. The writer unpacks
 * models with embedded images when the editor imports them. */
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#undef CGLTF_IMPLEMENTATION /* cgltf_write.h includes cgltf.h again */
#define CGLTF_WRITE_IMPLEMENTATION
#include <cgltf_write.h>
