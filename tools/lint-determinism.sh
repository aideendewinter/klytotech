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
if [[ -n "$hits" ]]; then
    echo "Nondeterministic calls in engine code (add '// determinism: <reason>' if intentional):"
    echo "$hits"
    exit 1
fi
echo "determinism lint: ok"
