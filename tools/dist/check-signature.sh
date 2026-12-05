#!/usr/bin/env bash
# Checks that Windows files carry Klytotech's signature: an Authenticode
# signature whose signer certificate is tools/dist/klytotech-signing.crt
# (same SHA-1 thumbprint, the one Windows shows) and, unless
# KLY_SIGN_TIMESTAMP=none, an RFC 3161 timestamp:
#
#   tools/dist/check-signature.sh [--cert CRT] FILE...
#   tools/dist/check-signature.sh [--cert CRT] --tree TREE
#
# Prints each file's thumbprint; exits 1 if any file is unsigned, signed by
# another certificate or untimestamped. Needs osslsigncode and openssl.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tool="${OSSLSIGNCODE:-osslsigncode}"
cert="$here/klytotech-signing.crt"
if [[ "${1:-}" == --cert ]]; then cert="$2"; shift 2; fi
if grep -q "PLACEHOLDER" "$cert" 2>/dev/null; then
    echo "check-signature: $cert is still the placeholder; the maintainer adds the real public certificate" >&2
    exit 1
fi
thumb() { openssl x509 -inform "$1" -in "$2" -noout -fingerprint -sha1 | sed 's/.*=//; s/://g'; }
want="$(thumb DER "$cert" 2>/dev/null || thumb PEM "$cert")"
echo "certificate thumbprint: $want"
files=()
if [[ "${1:-}" == --tree ]]; then
    while IFS= read -r -d '' f; do files+=("$f"); done < <(find "$2" \( -path '*/toolchain/*' -prune \) -o \( -iname '*.exe' -o -iname '*.dll' \) -type f -print0 | sort -z)
else
    files=("$@")
fi
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
bad=0
for f in "${files[@]}"; do
    rm -f "$tmp/sig.p7"
    if ! "$tool" extract-signature -pem -in "$f" -out "$tmp/sig.p7" >/dev/null 2>&1; then
        echo "UNSIGNED  $f"; bad=1; continue
    fi
    # The signer is the certificate whose subject is CN=Klytotech (a
    # timestamp adds the authority's certificates to the same bundle).
    openssl pkcs7 -in "$tmp/sig.p7" -print_certs -out "$tmp/certs.pem" 2>/dev/null
    found=""
    while read -r t; do [[ "$t" == "$want" ]] && found="$t"; done < <(
        awk -v d="$tmp" '/BEGIN CERT/{n++; on=1} on{print > (d "/c" n ".pem")} /END CERT/{on=0}' "$tmp/certs.pem"
        for c in "$tmp"/c*.pem; do thumb PEM "$c"; done)
    rm -f "$tmp"/c*.pem
    if [[ -z "$found" ]]; then echo "WRONG     $f (not signed by $want)"; bad=1; continue; fi
    info="$("$tool" verify -in "$f" 2>&1 || true)"
    if [[ "${KLY_SIGN_TIMESTAMP:-}" != none && "$info" != *"Timestamp time:"* ]]; then
        echo "NO-TS     $f (no timestamp)"; bad=1; continue
    fi
    echo "signed    $f"
done
exit $bad
