/* miniaudio implementation unit, with stb_vorbis for Ogg Vorbis decoding.
 *
 * Device I/O is compiled out: SDL owns the audio device (platform module)
 * and pulls mixed frames from the engine; tests render offline. The defines
 * live in the build (third_party/deps.zig) so every unit that includes
 * miniaudio.h sees the same configuration. */
#define STB_VORBIS_HEADER_ONLY
#include <extras/stb_vorbis.c>

#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#undef STB_VORBIS_HEADER_ONLY
#include <extras/stb_vorbis.c>
