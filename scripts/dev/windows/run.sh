#!/usr/bin/env bash
# Run the test suites, four at a time: with Wine in the container of test.sh, or on Windows
# itself in Git Bash. Usage: run.sh [SUITE...]
set -uo pipefail
export PYTHONUTF8=1 PYTHONDONTWRITEBYTECODE=1
cd "$(dirname "$0")/../../.."
[[ $# -gt 0 ]] || set -- platform open policy discovery grimmory providers citations pdf imports replace fetch settings completions browser papers writes mcp update grobid mirror
if command -v wine >/dev/null; then
  export wine=wine python=/python/python.exe programs='Z:\build' out=/out temp=/tmp
else
  export wine='' python=python programs="$PWD/target/cpp-windows" out="$PWD/target/windows-logs" temp
  temp="$(mktemp -d)"
  mkdir -p "$out"
fi
one() {
  local slash=/ words status try
  [[ -z "$wine" ]] || slash='\'
  words=("$python" tests/cpp/windows.py "tests/cpp/$1.py" "$programs${slash}paperbridge-cpp.exe")
  case $1 in
  replace) words+=("$programs${slash}replace-paper.exe") ;;
  platform | open) words=("$programs${slash}$1-tests.exe") ;;
  esac
  # Rosetta can end any program in Wine that uses sockets, with this message. Such a run says nothing
  # about ours. Its log is kept.
  for try in 1 2 3; do
    # Python in Wine can only write to a pipe. The platform tests need a file: Wine starts a desktop
    # process for their window, which would keep a pipe open.
    if [[ $1 == platform ]]; then
      timeout 300 $wine "${words[@]}" </dev/null >"$temp/$1.raw" 2>&1
      status=$?
    else
      timeout 300 $wine "${words[@]}" </dev/null 2>&1 | cat >"$temp/$1.raw"
      status=${PIPESTATUS[0]}
    fi
    grep -aq '^rosetta error' "$temp/$1.raw" || break
    echo "$1: Rosetta crashed in run $try"
    cp "$temp/$1.raw" "$out/$1.crashed-$try.log"
  done
  tr -d '\r' <"$temp/$1.raw" >"$temp/$1.log"
  cp "$temp/$1.log" "$out/$1.log"
  echo "$1: exit $status $(grep -aE '^Ran |^OK|^FAILED|^All tests|^test cases|^assertions' "$temp/$1.log" | tr '\n' ' ')"
  return "$status"
}
export -f one
# Wine's services keep the output of the program that starts them open.
[[ -z "$wine" ]] || wine cmd /c exit </dev/null >/dev/null 2>&1
printf '%s\n' "$@" | xargs -P 4 -I{} bash -c 'one {}'
failed=$?
[[ -z "$wine" ]] || wineserver --kill
exit "$failed"
