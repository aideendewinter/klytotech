#!/usr/bin/env bash
# Signs Windows executables, DLLs and installers in place with Klytotech's
# self-signed code-signing certificate (Authenticode, SHA-256, with an
# RFC 3161 timestamp so signatures outlive the certificate):
#
#   KLY_SIGN_PFX=key.pfx KLY_SIGN_PFX_PASSWORD=... tools/dist/sign.sh FILE...
#   tools/dist/sign.sh --tree TREE          every .exe and .dll under TREE
#
# Uses osslsigncode (Linux; $OSSLSIGNCODE to name it). The key never goes
# on a command line: the password is read from a private temporary file.
# KLY_SIGN_TIMESTAMP picks the timestamp server (default DigiCert's); with
# KLY_SIGN_TIMESTAMP=none no timestamp is added (local tests offline).
# Signing the bundled toolchain's own programs is skipped (toolchain/ holds
# Zig's and Slang's files as their projects released them).
set -euo pipefail
tool="${OSSLSIGNCODE:-osslsigncode}"
pfx="${KLY_SIGN_PFX:?set KLY_SIGN_PFX to the .pfx file}"
: "${KLY_SIGN_PFX_PASSWORD:?set KLY_SIGN_PFX_PASSWORD}"
ts="${KLY_SIGN_TIMESTAMP:-http://timestamp.digicert.com}"
files=()
if [[ "${1:-}" == --tree ]]; then
    while IFS= read -r -d '' f; do files+=("$f"); done < <(find "$2" \( -path '*/toolchain/*' -prune \) -o \( -iname '*.exe' -o -iname '*.dll' \) -type f -print0 | sort -z)
else
    files=("$@")
fi
[[ ${#files[@]} -gt 0 ]] || { echo "sign: nothing to sign" >&2; exit 1; }
pass="$(mktemp)"
trap 'rm -f "$pass"' EXIT
chmod 600 "$pass"
printf '%s' "$KLY_SIGN_PFX_PASSWORD" > "$pass"
for f in "${files[@]}"; do
    ok=0
    for attempt in 1 2 3 4; do
        args=(sign -pkcs12 "$pfx" -readpass "$pass" -h sha256 -n "Klytotech" -i "https://klytotech.dev" -in "$f" -out "$f.signed")
        [[ "$ts" != none ]] && args+=(-ts "$ts")
        rm -f "$f.signed"
        if "$tool" "${args[@]}" >/dev/null; then ok=1; break; fi
        echo "sign: $f: attempt $attempt failed (timestamp server?), retrying" >&2
        sleep $((attempt * 5))
    done
    [[ $ok == 1 ]] || { echo "sign: could not sign $f" >&2; exit 1; }
    chmod --reference="$f" "$f.signed" 2>/dev/null || true  # keep the mode (an unpacked tree runs from WSL)
    mv -f "$f.signed" "$f"
    echo "signed $f"
done
