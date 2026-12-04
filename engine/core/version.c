/* Klytotech — the engine's version. build.zig defines KLY_VERSION_STRING
 * from build.zig.zon's .version (tools/sanitize.sh gets it from `zig build
 * sanitize-prep`). */
#include "kly/base.h"

#ifndef KLY_VERSION_STRING
#error "KLY_VERSION_STRING is set by the build (build.zig.zon's .version)"
#endif

const char *kly_version(void) { return KLY_VERSION_STRING; }
