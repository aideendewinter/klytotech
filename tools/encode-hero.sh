#!/usr/bin/env bash
# Encodes the hero sequence (klyto-screenshots --set docs --only hero:
# FRAMES_DIR/frame-0001.png ...) into the homepage's video:
#   OUT_DIR/hero.webm   AV1 (SVT-AV1), for browsers that play it
#   OUT_DIR/hero.mp4    H.264, the fallback
#   OUT_DIR/hero-poster.webp  the first frame, shown before playback and
#                       with reduced motion
# Usage: tools/encode-hero.sh FRAMES_DIR OUT_DIR [FPS]   (needs ffmpeg; cwebp for the poster)
set -euo pipefail
frames=${1:?frames dir}; out=${2:?output dir}; fps=${3:-30}
[[ -f "$frames/frame-0001.png" ]] || { echo "no $frames/frame-0001.png" >&2; exit 1; }
mkdir -p "$out"
in=(-hide_banner -loglevel warning -y -framerate "$fps" -i "$frames/frame-%04d.png")
# Muted, looping background video: no audio track, faststart for the mp4.
ffmpeg "${in[@]}" -an -c:v libsvtav1 -preset 6 -crf 36 -pix_fmt yuv420p -g "$((fps * 4))" "$out/hero.webm"
ffmpeg "${in[@]}" -an -c:v libx264 -preset slow -crf 24 -pix_fmt yuv420p -profile:v high \
    -movflags +faststart "$out/hero.mp4"
if command -v cwebp >/dev/null; then
    cwebp -quiet -q 86 "$frames/frame-0001.png" -o "$out/hero-poster.webp"
else
    cp "$frames/frame-0001.png" "$out/hero-poster.png"
fi
ls -l "$out"/hero*
