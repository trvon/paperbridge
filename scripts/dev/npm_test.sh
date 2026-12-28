#!/usr/bin/env bash
# Install the npm packages into an empty folder and run the program through them.
# Usage: npm_test.sh PACKAGE, after scripts/package.sh. Uses no network.
set -euo pipefail
cd "$(dirname "$0")/../.."
package="$1" want="$(cat version.txt)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir "$work/packs" "$work/home"
export HOME="$work/home" npm_config_cache="$work/cache" PAPERBRIDGE_ALLOW_ZOTERO=0 PAPERBRIDGE_ALLOW_PROVIDERS=0
unset XDG_CONFIG_HOME XDG_DATA_HOME PAPERBRIDGE_CONFIG
for name in "$package" paperbridge; do
  (cd "npm/$name" && npm pack --silent --pack-destination "$work/packs" >/dev/null)
done
npm install --global --prefix "$work/prefix" --offline --omit=optional --silent "$work"/packs/*.tgz
program="$work/prefix/bin/paperbridge"
check() { [[ "$2" == *"$3"* ]] || { echo "$1: expected '$3' in: $2" >&2; exit 1; }; }
check version "$("$program" --version)" "$want"
check list "$("$program" papers list --json)" '{'
status=0
"$program" nonsense 2>/dev/null || status=$?
check "exit status" "$status" 2
request='{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}'
check server "$("$program" serve <<<"$request")" '"serverInfo"'
# It knows that npm installed it, so the reason is the permission.
check update "$("$program" update --json 2>&1 || true)" provider_disabled
echo "npm package $package works"
