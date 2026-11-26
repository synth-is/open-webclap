#!/usr/bin/env bash
# Build the Spectral Shift WebCLAP bundle into build/spectral-shift/web/spectral-shift.wclap, next to the test host. Needs Emscripten
# (emsdk) and the deps from fetch-deps.py.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${WEBCLAP_BUILD_DIR:-$ROOT/build/spectral-shift}"
WEB="$BUILD/web"
BUNDLE="$WEB/spectral-shift.wclap"

if ! command -v emcmake >/dev/null 2>&1; then
    for env in "${EMSDK:-}/emsdk_env.sh" "$HOME/emsdk/emsdk_env.sh" "$HOME/Development/emsdk/emsdk_env.sh"; do
        if [ -f "$env" ]; then source "$env" >/dev/null 2>&1; break; fi
    done
fi

python3 "$ROOT/scripts/fetch-deps.py"

emcmake cmake -S "$ROOT/ports/spectral-shift" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$BUILD" -j "${WEBCLAP_JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}"

# The bundle's page (ui/), the test host at web/
cp "$ROOT/modules/juce_webclap/js/"*.js "$ROOT/ports/spectral-shift/ui/"* "$BUNDLE/ui/"
cp "$ROOT/modules/juce_webclap/test-host/"* "$WEB/"
echo '["spectral-shift.wclap"]' > "$WEB/bundles.json"

# License and notices (LICENSE, NOTICES.md, licenses/)
source "$ROOT/scripts/bundle-license.sh"
bundle_license "$BUNDLE" "$ROOT/ports/spectral-shift/NOTICES.md.in" \
    "$ROOT/external/spectralshift/LICENSE.txt" MIT-spectralshift.txt \
    "$ROOT/external/signalsmith-stretch/LICENSE.txt" MIT-signalsmith-stretch.txt \
    "$ROOT/external/linear/LICENSE.txt" MIT-linear.txt \
    "$ROOT/external/fonts/DejaVu-LICENSE" DejaVu.txt \
    "${JUCE_CORE_LICENSES[@]}" "${JUCE_GRAPHICS_LICENSES[@]}"

# The archive hosts import (openDAW: Import WebCLAP...)
python3 "$ROOT/scripts/pack-wclap.py" "$BUNDLE" "$BUILD/spectral-shift.wclap.tar.gz"
echo "Built $BUNDLE — serve the test host with: python3 $ROOT/scripts/serve.py $WEB"
