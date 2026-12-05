/* The bright star catalogue (kly/celestial.h): the Yale Bright Star
 * Catalogue's stars as unit vectors in the J2000 equatorial frame, from
 * the generated table (tools/gen-stars.py). */
#include "celestial_internal.h"

static const KlyCatalogueStar g_stars[] = {
#include "stars_bsc5.inc"
};

uint32_t kly_celestial_catalogue(const KlyCatalogueStar **out) {
    *out = g_stars;
    return (uint32_t)(sizeof g_stars / sizeof g_stars[0]);
}
