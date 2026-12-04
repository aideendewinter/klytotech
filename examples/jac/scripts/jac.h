/* Types more than one of Jac's scripts reads. */
#ifndef JAC_H
#define JAC_H
#include "kly/script.h"

/* On the player: health, deaths, the world shift in flight; the HUD binds
 * to it (JacVitals.c). */
#define JAC_VITALS_FIELDS(F)                                      \
    F(float, health, KLY_RANGE(0.0, 1000.0))                      \
    F(float, max_health, KLY_RANGE(1.0, 1000.0))                  \
    F(uint32_t, deaths, KLY_READ_ONLY)                            \
    F(bool, dead, KLY_READ_ONLY)                                  \
    F(uint32_t, shift, KLY_TRANSIENT KLY_HIDDEN)
KLY_SCRIPT_TYPE(JacVitals, JAC_VITALS_FIELDS)
#endif
