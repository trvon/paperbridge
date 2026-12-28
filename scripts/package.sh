#!/usr/bin/env bash
# Make the release archive of one platform and put the program in its npm package.
# Usage: scripts/package.sh TARGET PROGRAM VERSION
# Writes target/dist/paperbridge-vVERSION-TARGET.tar.gz (.zip for Windows).
set -euo pipefail
cd "$(dirname "$0")/.."
target="$1" program="$2" version="$3"
case "$target" in
aarch64-apple-darwin) package=darwin-arm64 ;;
x86_64-apple-darwin) package=darwin-x64 ;;
x86_64-unknown-linux-gnu) package=linux-x64 ;;
x86_64-pc-windows-msvc) package=win32-x64 ;;
*) echo "Unknown target: $target" >&2 && exit 2 ;;
esac
name=paperbridge
strip=(strip -x)
case "$target" in
*windows*) name=paperbridge.exe strip=("$LLVM_MINGW/bin/llvm-strip") ;;
*linux*) strip=(strip) ;;
esac
stage="target/dist/$target"
mkdir -p "$stage"
"${strip[@]}" -o "$stage/$name" "$program"
chmod 755 "$stage/$name"
# The system then refuses injected libraries and writable code.
[[ "$target" != *darwin ]] || codesign --force --sign - --options runtime "$stage/$name"
archive="target/dist/paperbridge-v$version-$target"
if [[ "$target" == *windows* ]]; then
  python3 -c 'import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED) as archive:
    archive.write(sys.argv[2], "paperbridge.exe")' "$archive.zip" "$stage/$name"
else
  tar czf "$archive.tar.gz" -C "$stage" "$name"
fi
cp "$stage/$name" "npm/$package/"
echo "Packaged $archive and npm/$package/$name"
