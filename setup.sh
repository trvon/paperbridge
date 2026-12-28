#!/usr/bin/env bash
# Build paperbridge from source, install it and connect Zotero.
# Usage: ./setup.sh [BIN_DIR]
set -euo pipefail
cd "$(dirname "$0")"
bin="${1:-$HOME/.local/bin}"

missing=()
for tool in conan meson ninja zig; do
  command -v "$tool" >/dev/null || missing+=("$tool")
done
if [[ ${#missing[@]} -gt 0 ]]; then
  echo "Install these first: ${missing[*]}. npm install -g paperbridge needs no build." >&2
  exit 1
fi

scripts/install-cpp.sh "$bin"

config="$("$bin/paperbridge" config path)"
if [[ ! -f "$config" && -t 0 && "${PAPERBRIDGE_SETUP_NONINTERACTIVE:-0}" != 1 ]]; then
  "$bin/paperbridge" config init || echo "Zotero is not connected. Later: paperbridge config init" >&2
fi

cat <<EOF

Next:
  paperbridge papers search "retrieval augmented generation" --limit 5
  paperbridge config snippet claude    # or opencode, pi
EOF
[[ ":$PATH:" == *":$bin:"* ]] || echo "Add $bin to your PATH."
