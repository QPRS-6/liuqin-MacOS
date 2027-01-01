#!/bin/bash
# Build the NativeMetal V2 plugin and regenerate the wireless runtime addon/trust bundle.
# For the full kernel/payload/image build use scripts/build-all-mac001.sh.
set -euo pipefail
source "$(dirname "$0")/../env.sh"
ROOT="$LIUQIN_MAC"
OUT="$CORE/out/liuqin/macos-27.3-26C5035r/liuqin_macos27"
TREE="$OUT/tree"
[ -d "$TREE" ] || { echo "missing $TREE; run ./unixnu tree first (docs/BUILD-mac001.md)" >&2; exit 1; }
mkdir -p "$ROOT/logs"
python3 "$ROOT/migration/scripts/build-native-metal-plugin.py" \
  --source "$ROOT/migration/drivers/NativeMetal" --target macos27 \
  --work "$ROOT/migration/build/native-metal-v2-work" --no-seed-cache \
  --mesa-arm64e "$TREE/build/mesa-tu-macos27" \
  --mesa-src "$TREE/.cache/mesa-work" \
  --pagesize 16384 \
  > "$ROOT/logs/build-native-metal.log" 2>&1
python3 "$ROOT/scripts/native-runtime-mac001.py" --wireless > "$ROOT/logs/runtime-wifi.log" 2>&1
echo "NativeMetal plugin + runtime-wifi ready. Run scripts/build-all-mac001.sh (or SKIP_METAL=1) to rebuild images."
