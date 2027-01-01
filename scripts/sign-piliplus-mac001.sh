#!/bin/bash
# Run on the Mac holding the signing identity, with the original DMG mounted.
set -euo pipefail
src="${1:-/Volumes/PiliPlus/PiliPlus.app}"
identity="${2:-}"
out="$PWD/PiliPlus-2.2.2-5717-team-mac001.zip"
[[ -d "$src" && ! -L "$src" ]] || { echo "Mount the original PiliPlus DMG first." >&2; exit 1; }
plist="$src/Contents/Info.plist"
[[ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$plist")" == com.example.piliplus &&
   "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$plist")" == 5717 ]] || exit 1
codesign --verify --deep --strict --all-architectures "$src"
frameworks=("$src"/Contents/Frameworks/*.framework)
[[ ${#frameworks[@]} == 27 ]] || { echo "Unexpected framework count" >&2; exit 1; }
echo "Verified input: build 5717, ${#frameworks[@]} frameworks"
if [[ -z "$identity" ]]; then
    echo "Preflight only. Supply the full Apple Development or Developer ID Application identity as argument 2."
    security find-identity -v -p codesigning
    exit 0
fi
case "$identity" in
    "Apple Development: "*|"Developer ID Application: "*) ;;
    *) echo "Expected an Apple signing identity, not ad hoc signing." >&2; exit 1 ;;
esac
security find-identity -v -p codesigning | grep -F "\"$identity\"" >/dev/null || exit 1
[[ ! -e "$out" && ! -L "$out" ]] || { echo "Output already exists: $out" >&2; exit 1; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/PiliPlus-mac001.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
app="$tmp/PiliPlus.app"
ditto "$src" "$app"
codesign -d --arch arm64 --entitlements :- "$src" > "$tmp/app.plist"
for key in com.apple.security.get-task-allow com.apple.security.cs.disable-library-validation; do
    if /usr/libexec/PlistBuddy -c "Print :$key" "$tmp/app.plist" >/dev/null 2>&1; then
        /usr/libexec/PlistBuddy -c "Delete :$key" "$tmp/app.plist"
    fi
done
team() { codesign -dv --arch arm64 "$1" 2>&1 | sed -n 's/^TeamIdentifier=//p'; }
for f in "$app"/Contents/Frameworks/*.framework; do
    [[ -d "$f" && ! -L "$f" ]] || exit 1
    codesign --force --sign "$identity" "$f"
done
codesign --force --sign "$identity" --entitlements "$tmp/app.plist" --generate-entitlement-der "$app"
expected=$(team "$app")
[[ "$expected" =~ ^[A-Z0-9]{10}$ ]] || exit 1
for f in "$app"/Contents/Frameworks/*.framework; do
    [[ "$(team "$f")" == "$expected" ]] || { echo "Team mismatch: $f" >&2; exit 1; }
done
codesign --verify --deep --strict --all-architectures "$app"
ditto -c -k --keepParent --sequesterRsrc "$app" "$out"
echo "Verified Team ID $expected for app and 27 frameworks: $out"
