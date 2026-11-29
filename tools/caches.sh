# Sourced by the tools/ scripts: the build caches under ~/.cache (or
# $XDG_CACHE_HOME) and their pruning, so many checkouts (worktrees) don't
# fill the disk. See docs/conventions.md ("Build caches").
#
#   klytotech-sanitize/<key>  tools/sanitize.sh's objects, one per checkout
#                             (key = cksum of its path), holding `checkout`
#                             (the path) and `last-used`. Each sanitize run
#                             first deletes the caches whose checkout no
#                             longer exists and those unused for
#                             KLY_CACHE_MAX_AGE_DAYS (default 14; 0 = never).
#                             A cache older than `checkout` files learns its
#                             path from its objects' debug info (checked
#                             against its key); one whose path can't be
#                             found goes by age only.
#   klytotech-zig             zig's cache, shared by every checkout
#                             (tools/test.sh, test-windows.sh, sanitize.sh's
#                             zig steps). Zig can't lose single entries (a
#                             manifest whose output is gone fails the build),
#                             so it is wiped whole, and only while no tool run
#                             holds it (flock on klytotech-zig.lock), when the
#                             disk has less than KLY_CACHE_MIN_FREE_GB free
#                             (default 40), it is larger than
#                             KLY_ZIG_CACHE_MAX_GB (default 150; measured in
#                             the background at most every 6 hours, acted on
#                             by the next run) or it wasn't used for
#                             KLY_CACHE_MAX_AGE_DAYS. 0 turns a limit off.
#
# KLY_CACHE_PRUNE=0 turns all pruning off. What is removed is printed.

kly_cache_home="${XDG_CACHE_HOME:-$HOME/.cache}"

kly_cache_note() { echo "caches: $*" >&2; }

# True if path's mtime is more than $2 minutes ago.
kly_cache_older() { [[ -n "$(find "$1" -maxdepth 0 -mmin +"$2" 2>/dev/null)" ]]; }

kly_cache_key() { printf '%s' "$1" | cksum | cut -d' ' -f1; }

# The checkout a sanitize cache's objects were compiled from: their debug
# info names the sources by absolute path. Empty if not found or if it
# doesn't hash to the cache's key.
kly_sanitize_recover() {
    local dir="$1" obj path
    obj="$dir/obj/engine_core_mem.c.o"
    [[ -f "$obj" ]] || return 0
    path="$(grep -a -o -m1 -E '/[[:print:]]*/engine/core/mem\.c' "$obj" 2>/dev/null | head -1 || true)"
    path="${path%/engine/core/mem.c}"
    [[ -n "$path" && "$(kly_cache_key "$path")" == "$(basename "$dir")" ]] && printf '%s\n' "$path"
    return 0
}

# Marks `current` as the cache of checkout `root` (used now) and deletes
# the other keyed caches beside it that are due (see above).
kly_sanitize_caches() {
    local current="$1" root="$2" parent days d key path used why
    parent="$(dirname "$current")"
    mkdir -p "$current"
    printf '%s\n' "$root" > "$current/checkout"
    touch "$current/last-used"
    [[ "${KLY_CACHE_PRUNE:-1}" == 0 ]] && return 0
    days="${KLY_CACHE_MAX_AGE_DAYS:-14}"
    for d in "$parent"/*; do
        [[ -d "$d" && "$d" != "$current" ]] || continue
        key="$(basename "$d")"
        [[ "$key" =~ ^[0-9]+$ ]] || continue # only caches keyed by checkout
        path=""
        [[ -f "$d/checkout" ]] && path="$(head -1 "$d/checkout")"
        if [[ -z "$path" ]]; then
            path="$(kly_sanitize_recover "$d")"
            [[ -n "$path" ]] && printf '%s\n' "$path" > "$d/checkout"
        fi
        used="$d/last-used"
        [[ -e "$used" ]] || used="$d/.headers-stamp"
        why=""
        if [[ -n "$path" && ! -d "$path" ]]; then
            why="its checkout $path is gone"
        elif [[ "$days" != 0 && -e "$used" ]] && kly_cache_older "$used" $((days * 1440)); then
            why="unused for more than $days days"
        fi
        [[ -n "$why" ]] || continue
        kly_cache_note "removing $d ($why; $(du -sh "$d" 2>/dev/null | cut -f1))"
        rm -rf "$d"
    done
}

# Wipes the zig cache when due and nobody holds it; fd 9 is its lock.
kly_zig_cache_prune() {
    local cache="$1" why="" days max minfree free size w
    days="${KLY_CACHE_MAX_AGE_DAYS:-14}"
    max="${KLY_ZIG_CACHE_MAX_GB:-150}"
    minfree="${KLY_CACHE_MIN_FREE_GB:-40}"
    [[ -d "$cache" ]] || return 0
    free="$(df -Pk "$cache" 2>/dev/null | awk 'NR == 2 { print int($4 / 1048576) }')"
    size="$(cat "$cache.size" 2>/dev/null || true)"
    if [[ "$minfree" != 0 && -n "$free" ]] && (( free < minfree )); then
        why="only ${free}G free on its disk"
    elif [[ "$max" != 0 && "$size" =~ ^[0-9]+$ ]] && (( size > max * 1048576 )); then
        why="$((size / 1048576))G, over ${max}G"
    elif [[ "$days" != 0 && -e "$cache.used" ]] && kly_cache_older "$cache.used" $((days * 1440)); then
        why="unused for more than $days days"
    fi
    if [[ -n "$why" ]]; then
        if flock -xn 9; then
            kly_cache_note "wiping $cache ($why)"
            w="$cache.wipe.$$"
            if mv "$cache" "$w"; then
                rm -f "$cache.size"
                nohup rm -rf "$w" >/dev/null 2>&1 9>&- &
            fi
            flock -u 9
        else
            kly_cache_note "$cache is due for a wipe ($why) but another run is using it"
        fi
    fi
    # wipes a run didn't finish (nobody uses a renamed cache)
    for w in "$cache".wipe.*; do
        [[ -d "$w" ]] || continue
        kill -0 "${w##*.}" 2>/dev/null && continue
        nohup rm -rf "$w" >/dev/null 2>&1 9>&- &
    done
    return 0
}

# Prunes the shared zig cache when due, then holds it (a shared lock on
# fd 9) until the calling script exits, and measures it in the background
# when the last size is old.
kly_zig_cache() {
    local cache="$1"
    mkdir -p "$(dirname "$cache")"
    command -v flock >/dev/null 2>&1 || return 0 # no locking: never wipe
    exec 9>>"$cache.lock"
    [[ "${KLY_CACHE_PRUNE:-1}" != 0 ]] && kly_zig_cache_prune "$cache"
    flock -s 9
    mkdir -p "$cache"
    touch "$cache.used"
    if [[ "${KLY_ZIG_CACHE_MAX_GB:-150}" != 0 ]] && { [[ ! -f "$cache.size" ]] || kly_cache_older "$cache.size" 360; }; then
        # claims the measurement (the old size stays until it's done); du
        # keeps the shared lock (fd 9), so no wipe runs meanwhile
        [[ -f "$cache.size" ]] && touch "$cache.size" || echo 0 > "$cache.size"
        (
            set +eo pipefail
            kb="$(du -sk "$cache" 2>/dev/null | cut -f1)" # files vanishing under concurrent builds only warn
            [[ "$kb" =~ ^[0-9]+$ ]] && echo "$kb" > "$cache.size.$$" && mv "$cache.size.$$" "$cache.size"
        ) >/dev/null 2>&1 &
    fi
    return 0
}
