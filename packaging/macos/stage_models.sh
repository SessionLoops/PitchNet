#!/usr/bin/env bash
# Copies the models a macOS release build loads into build/installer-models/models,
# the folder packaging/macos/PitchNet.pkgproj installs to
# /Library/Application Support/Session Loops/PitchNet/models. Run it before
# packagesbuild. Copying by name keeps anything else in Resources/models out of
# the installer, and a missing model stops here instead of shipping without it.
#
# Not shipped: SwiftF0, FCPE and its tables and RMVPE (debug-only detectors; release
# builds use AstraF0) and pc_nsf_hifigan.onnx (macOS uses the CoreML vocoder).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODELS_SRC="$ROOT_DIR/Resources/models"
DEST="$ROOT_DIR/build/installer-models/models"

RELEASE_MODELS=(
    astra_f0.onnx             # pitch detector, also used by the input-type classifier
    pc_nsf_hifigan.mlmodelc   # vocoder (CoreML; a directory)
    basic_pitch_nmp.onnx      # polyphonic note evidence / input-type classifier
    yamnet.onnx               # input-type classifier (voice check)
    GAME/encoder.onnx         # GAME note segmentation
    GAME/segmenter.onnx
    GAME/estimator.onnx
    GAME/bd2dur.onnx
    GAME/dur2bd.onnx
    GAME/config.json
)

missing=0
for m in "${RELEASE_MODELS[@]}"; do
    if [ ! -e "$MODELS_SRC/$m" ]; then
        echo "Missing model: $MODELS_SRC/$m" >&2
        missing=1
    fi
done
if [ "$missing" -ne 0 ]; then
    echo "Configure the build again to download missing models (CMake fetches GAME," >&2
    echo "basic_pitch_nmp.onnx and yamnet.onnx), then rerun this script." >&2
    exit 1
fi

rm -rf "$DEST"
for m in "${RELEASE_MODELS[@]}"; do
    mkdir -p "$DEST/$(dirname "$m")"
    cp -R "$MODELS_SRC/$m" "$DEST/$m"
done
# cp keeps each source file's mode, and the installer keeps it too (owned by
# root). A model that is 0600 on the build machine (basic_pitch_nmp.onnx was)
# installs unreadable to the user, so the app fails to load it and silently
# runs without it. Make every staged model world-readable.
chmod -R u+rwX,go+rX,go-w "$DEST"
echo "Staged release models in $DEST"
