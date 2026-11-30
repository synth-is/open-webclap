#!/usr/bin/env bash
# Build the Wolf Shaper WebCLAP bundle into build/wolf-shaper/web/wolf-shaper.wclap, next to the test host. Needs
# Emscripten (emsdk) and the deps from fetch-deps.py. Wolf Shaper is a DPF plugin: module.wasm is DPF's own CLAP
# target compiled to wasm (no JUCE, no editor page).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${WEBCLAP_BUILD_DIR:-$ROOT/build/wolf-shaper}"
WEB="$BUILD/web"
BUNDLE="$WEB/wolf-shaper.wclap"

if ! command -v emcmake >/dev/null 2>&1; then
    for env in "${EMSDK:-}/emsdk_env.sh" "$HOME/emsdk/emsdk_env.sh" "$HOME/Development/emsdk/emsdk_env.sh"; do
        if [ -f "$env" ]; then source "$env" >/dev/null 2>&1; break; fi
    done
fi

python3 "$ROOT/scripts/fetch-deps.py"

emcmake cmake -S "$ROOT/ports/wolf-shaper" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$BUILD" -j "${WEBCLAP_JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}"

# The bundle's page (ui/), the test host at web/
mkdir -p "$BUNDLE/ui"
cp "$ROOT/ports/wolf-shaper/ui/"* "$BUNDLE/ui/"
cp "$ROOT/modules/juce_webclap/test-host/"* "$WEB/"
echo '["wolf-shaper.wclap"]' > "$WEB/bundles.json"

# License and notices (LICENSE, NOTICES.md, licenses/). bundle_license writes the AGPL LICENSE every JUCE bundle
# ships; this bundle contains no JUCE, so its LICENSE is the plugin's GPL-3.0.
source "$ROOT/scripts/bundle-license.sh"
bundle_license "$BUNDLE" "$ROOT/ports/wolf-shaper/NOTICES.md.in" \
    "$ROOT/external/wolf-shaper/LICENSE" GPL-3.0-wolf-shaper.txt \
    "$ROOT/external/wolf-shaper/dpf/LICENSE" MIT-DPF.txt \
    "$ROOT/external/wolf-shaper/libs/DSPFilters/README.md" MIT-DSPFilters.txt
cp "$ROOT/ports/wolf-shaper/LICENSE" "$BUNDLE/LICENSE"

# The archive hosts import (openDAW: Import WebCLAP...)
python3 "$ROOT/scripts/pack-wclap.py" "$BUNDLE" "$BUILD/wolf-shaper.wclap.tar.gz"
echo "Built $BUNDLE — serve the test host with: python3 $ROOT/scripts/serve.py $WEB"
