#!/usr/bin/env bash
# Build the Scintilla FM-1 WebCLAP bundle into build/scintilla-fm1/web/scintilla-fm1.wclap. Needs Emscripten
# (emsdk, e.g. EMSDK=$HOME/wclap-native/emsdk) and the deps from fetch-deps.py.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SLUG="scintilla-fm1"
PIN="c9465b4fa67d65d6d099ae679d6e8430058bd841"
BUILD="${WEBCLAP_BUILD_DIR:-$ROOT/build/$SLUG}"
WEB="$BUILD/web"
BUNDLE="$WEB/$SLUG.wclap"

if ! command -v emcmake >/dev/null 2>&1; then
    for env in "${EMSDK:-}/emsdk_env.sh" "$HOME/wclap-native/emsdk/emsdk_env.sh" "$HOME/emsdk/emsdk_env.sh" "$HOME/Development/emsdk/emsdk_env.sh"; do
        if [ -f "$env" ]; then source "$env" >/dev/null 2>&1; break; fi
    done
fi

python3 "$ROOT/scripts/fetch-deps.py"

emcmake cmake -S "$ROOT/ports/$SLUG" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$BUILD" -j "${WEBCLAP_JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}"

# License and notices. Unlike the JUCE ports this bundle is GPL-3.0-only (the engine and the wrapper; no JUCE),
# with the CLAP headers under MIT. bundle-license.sh hardcodes the AGPL LICENSE, so this is done by hand.
remote="$(git -C "$ROOT" remote get-url origin | sed -e 's|^git@github.com:|https://github.com/|' -e 's|\.git$||')"
source_url="$remote/tree/$(git -C "$ROOT" rev-parse HEAD)"
if [ -n "$(git -C "$ROOT" status --porcelain)" ]; then
    source_url="$source_url (plus uncommitted changes: not a release build)"
fi
upstream="https://github.com/joakimeriksson/scintilla-fm1/tree/$PIN"

rm -rf "$BUNDLE/licenses"
mkdir -p "$BUNDLE/licenses"
cp "$ROOT/ports/$SLUG/LICENSE" "$BUNDLE/LICENSE"
cp "$ROOT/external/clap/LICENSE" "$BUNDLE/licenses/clap-MIT.txt"
sed -e "s|@SOURCE_URL@|$source_url|" -e "s|@UPSTREAM@|$upstream|" "$ROOT/ports/$SLUG/NOTICES.md.in" > "$BUNDLE/NOTICES.md"

# The webview UI (clap.gui + clap.webview/3): a pure-JS page the host loads from the bundle
rm -rf "$BUNDLE/ui"
mkdir -p "$BUNDLE/ui"
cp "$ROOT/ports/$SLUG/ui/"* "$BUNDLE/ui/"

# The archive hosts import (openDAW: Import WebCLAP...)
python3 "$ROOT/scripts/pack-wclap.py" "$BUNDLE" "$BUILD/$SLUG.wclap.tar.gz"
echo "Built $BUNDLE"
