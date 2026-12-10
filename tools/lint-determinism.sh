#!/usr/bin/env bash
# Flags wall-clock reads and unseeded randomness in engine code.
#
# A line may opt out with a trailing comment explaining why it can't affect
# simulation state:   // determinism: <reason>
# Presentation-only modules (rhi, render), developer tooling that only times
# builds and reloads (module), and the platform layer implementations
# (engine/core/thread.c, engine/core/rng.c) are exempt.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
pattern='\b(rand|srand|random|drand48|time|clock|gettimeofday|clock_gettime|QueryPerformanceCounter|GetTickCount64?|timespec_get|kly_time_ns|kly_rng_entropy)[[:space:]]*\('
exempt_files='^engine/(core/thread\.c|core/rng\.c|rhi/|render/|module/)'
hits=$(grep -rnE "$pattern" engine --include='*.c' --include='*.h' \
        | grep -vE "^[^:]+:[0-9]+:.*// determinism:" \
        | grep -vE "$exempt_files" \
        | grep -vE "^[^:]+:[0-9]+:[[:space:]]*(\*|/\*|//)" || true)
status=0
if [[ -n "$hits" ]]; then
    echo "Nondeterministic calls in engine code (add '// determinism: <reason>' if intentional):"
    echo "$hits"
    status=1
fi

# libm transcendentals round differently between C libraries (glibc, mingw,
# the MSVC CRT), so bake and simulation code, whose output must be the same
# bytes on every platform, uses the cm_* math (engine/character) instead.
# Comments are stripped before matching; the same opt-out applies.
det_sources=(engine/character engine/physics engine/water/water_sim.c engine/anim engine/celestial/celestial_eval.c
             engine/core/math.c engine/core/detmath.c engine/runtime/runtime.c engine/camera/camera.c)
libm='\b(cbrt|pow|exp|exp2|expm1|log|log2|log10|log1p|sin|cos|tan|asin|acos|atan|atan2|sinh|cosh|tanh|asinh|acosh|atanh|hypot|sincos|erf|erfc|tgamma|lgamma)[fl]?[[:space:]]*\('
libm_hits=$(grep -rnE "$libm" "${det_sources[@]}" --include='*.c' --include='*.h' \
        | grep -vE "^[^:]+:[0-9]+:.*// determinism:" \
        | sed -E -e 's#/\*([^*]|\*+[^*/])*\*+/##g' -e 's#//.*##' \
        | grep -vE "^[^:]+:[0-9]+:[[:space:]]*(\*|/\*)" \
        | grep -E "$libm" || true)
if [[ -n "$libm_hits" ]]; then
    echo "libm transcendentals in bake or simulation code (use the cm_* math, or add '// determinism: <reason>'):"
    echo "$libm_hits"
    status=1
fi
[[ $status -eq 0 ]] && echo "determinism lint: ok"
exit $status
