#!/usr/bin/env bash
# Dedicated integration fixture. Never mount a personal library.
set -euo pipefail
cd "$(dirname "$0")/../.."
umask 077
state="${XDG_STATE_HOME:-$HOME/.local/state}/paperbridge/grimmory-test"
mkdir -p "$state"
if [[ ! -f "$state/db.env" ]]; then
    db=$(openssl rand -hex 24)
    root=$(openssl rand -hex 24)
    (set -C; printf 'FIXTURE_DB_PASSWORD=%s\nFIXTURE_ROOT_PASSWORD=%s\n' "$db" "$root" > "$state/db.env")
fi
exec docker compose --env-file "$state/db.env" -f tests/grimmory/compose.yaml "$@"
