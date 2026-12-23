#!/usr/bin/env bash
# Build the C++ release and install it as paperbridge, with its skill.
# Usage: scripts/install-cpp.sh [BIN_DIR] [SKILL_DIR]
# Needs conan, meson, ninja, zig 0.15-0.17, CLI11 and nlohmann_json. Does not touch settings or papers.
set -euo pipefail

cd "$(dirname "$0")/.."
bin="${1:-$HOME/.local/bin}"
skill="${2:-$HOME/.claude/skills/paperbridge}"
build=target/cpp-dist

# Static, so the program needs only libraries that come with the system.
conan install . -pr:a conan/hardened -of target/cpp-static -s build_type=Release --build=missing
export PKG_CONFIG_PATH="$PWD/target/cpp-static${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
if [[ ! -d "$build" ]]; then
  dead_strip=-Wl,--gc-sections
  [[ "$(uname)" == Darwin ]] && dead_strip=-Wl,-dead_strip
  env -u CPPFLAGS -u LDFLAGS meson setup "$build" --buildtype=release \
    -Db_lto=true -Db_lto_mode=thin "-Dcpp_link_args=$dead_strip"
fi
meson compile -C "$build" paperbridge-cpp

# Replace by rename: a running server keeps the old file.
mkdir -p "$bin"
staged="$(mktemp "$bin/.paperbridge.XXXXXX")"
trap 'rm -f "$staged"' EXIT
strip -x -o "$staged" "$build/paperbridge-cpp"
chmod 755 "$staged"
# The system then refuses injected libraries and writable code.
[[ "$(uname)" == Darwin ]] && codesign --force --sign - --options runtime "$staged"
"$staged" --version
mv -f "$staged" "$bin/paperbridge"

if [[ -L "$skill" ]]; then
  echo "Skill not installed: $skill is a link that another tool manages." >&2
else
  mkdir -p "$skill"
  install -m 644 docs/skill-next.md "$skill/SKILL.md"
fi
echo "Installed $bin/paperbridge. Build the search index once: paperbridge papers reindex"
