#!/usr/bin/env bash
# Build the C++ release and install it as paperbridge, with its skill.
# Usage: scripts/install-cpp.sh [BIN_DIR] [SKILL_DIR]
# Needs conan, meson, ninja and zig 0.15-0.17, on Linux also Clang 20 with libc++.
# Does not touch settings or papers.
set -euo pipefail

cd "$(dirname "$0")/.."
bin="${1:-$HOME/.local/bin}"
skill="${2:-$HOME/.claude/skills/paperbridge}"
build=target/cpp-dist

# Static, so the program needs only libraries that come with the system.
profiles=(-pr:a conan/hardened)
native=()
if [[ "$(uname)" == Linux ]]; then
  profiles+=(-pr:a conan/linux)
  native=(--native-file conan/linux.ini)
fi
conan install . "${profiles[@]}" -of target/cpp-static -s build_type=Release --build=missing
export PKG_CONFIG_PATH="$PWD/target/cpp-static${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
if [[ ! -d "$build" ]]; then
  dead_strip=-Wl,--gc-sections
  [[ "$(uname)" != Darwin ]] || dead_strip=-Wl,-dead_strip
  env -u CPPFLAGS -u LDFLAGS meson setup "$build" ${native[@]+"${native[@]}"} --buildtype=release \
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
[[ "$(uname)" != Darwin ]] || codesign --force --sign - --options runtime "$staged"
"$staged" --version
mv -f "$staged" "$bin/paperbridge"

if [[ -L "$skill" ]]; then
  echo "Skill not installed: $skill is a link that another tool manages." >&2
else
  mkdir -p "$skill"
  install -m 644 docs/skill.md "$skill/SKILL.md"
fi
echo "Installed $bin/paperbridge. Build the search index once: paperbridge papers reindex"
