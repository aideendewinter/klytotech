#!/usr/bin/env bash
# Makes a throwaway self-signed code-signing certificate for testing the
# signing scripts locally (never for releases, never committed):
#
#   tools/dist/make-test-cert.sh DIR      writes DIR/test.pfx (password
#                                         "test"), DIR/test.crt and prints
#                                         its SHA-1 thumbprint
#
# The release key is made once by the maintainer the same way (with a
# strong password and a longer lifetime) and kept only as the repository
# secrets KLY_SIGN_PFX_BASE64 and KLY_SIGN_PFX_PASSWORD; its public
# certificate is tools/dist/klytotech-signing.crt.
set -euo pipefail
dir="$1"
mkdir -p "$dir"
openssl req -x509 -newkey rsa:3072 -sha256 -days 30 -nodes -subj "/CN=Klytotech" \
    -addext "keyUsage=critical,digitalSignature" -addext "extendedKeyUsage=codeSigning" \
    -keyout "$dir/test.key" -out "$dir/test.pem" 2>/dev/null
openssl pkcs12 -export -inkey "$dir/test.key" -in "$dir/test.pem" -out "$dir/test.pfx" -passout pass:test
openssl x509 -in "$dir/test.pem" -outform DER -out "$dir/test.crt"
rm -f "$dir/test.key"
openssl x509 -in "$dir/test.pem" -noout -fingerprint -sha1 | sed 's/.*=//; s/://g'
