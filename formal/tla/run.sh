#!/usr/bin/env bash
# Model-check RouterPermits, PdfChild, BrowserTab, LibraryPages, CorpusImport, McpCalls,
# CacheIndex and MergeFetchDecide.
#
# The main config must pass. Each seeded-bug and witness config must fail
# on its expected invariant; any other outcome (pass, parse error, wrong
# invariant, deadlock, Java error) fails this script.
#
# Env:
#   TLA2TOOLS_JAR   use this jar instead of downloading (hash still checked)
#   TLA_CACHE_DIR   download cache (default: $XDG_CACHE_HOME/paperbridge/tla)
#   TLC_WORKERS     TLC -workers for passing configs (default: 1); bug and
#                   witness configs always use 1 so the first violation
#                   reported is deterministic
#   TLA_FULL        1 also runs the large configs (_Split, _Undo2,
#                   _PairVeto2, _RedoCycle); CI runs them nightly
set -euo pipefail

TLA_VERSION="v1.7.4"
TLA_SHA256="936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88"
TLA_URL="https://github.com/tlaplus/tlaplus/releases/download/${TLA_VERSION}/tla2tools.jar"

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  else
    shasum -a 256 "$1" | awk '{print $1}'
  fi
}

check_jar() {
  local got
  got="$(sha256 "$1")"
  if [[ "$got" != "$TLA_SHA256" ]]; then
    echo "run.sh: $1: sha256 $got, expected $TLA_SHA256" >&2
    return 1
  fi
}

if [[ -n "${TLA2TOOLS_JAR:-}" ]]; then
  jar="$TLA2TOOLS_JAR"
else
  cache="${TLA_CACHE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/paperbridge/tla}"
  jar="$cache/tla2tools-${TLA_VERSION}.jar"
  if [[ ! -f "$jar" ]]; then
    mkdir -p "$cache"
    tmp="$(mktemp "$cache/tla2tools.XXXXXX")"
    echo "run.sh: downloading $TLA_URL"
    curl -fsSL --retry 3 -o "$tmp" "$TLA_URL"
    check_jar "$tmp" || { rm -f "$tmp"; exit 1; }
    mv "$tmp" "$jar"
  fi
fi
check_jar "$jar"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

failures=0

# run_tlc <cfg> <expected invariant | "live" | "pass:<min distinct states>">
# TLC exits 0 when no error is found, 12 on a safety violation and 13 on a liveness
# violation. It does not name a violated property, so a "live" config has only one.
run_tlc() {
  local cfg="$1" expect="$2" log rc=0 start end workers=1 min=0
  if [[ "$expect" == pass:* ]]; then
    min="${expect#pass:}"
    expect=""
    workers="${TLC_WORKERS:-1}"
  fi
  log="$workdir/${cfg%.cfg}.log"
  start=$(date +%s)
  (cd "$here" && java -XX:+UseParallelGC -Djava.io.tmpdir="$workdir" -cp "$jar" tlc2.TLC \
      -workers "$workers" -metadir "$workdir/meta-${cfg%.cfg}" \
      -config "$cfg" "$spec") >"$log" 2>&1 || rc=$?
  end=$(date +%s)
  local stats depth distinct
  stats="$(grep -E 'distinct states found' "$log" | tail -1 || true)"
  depth="$(grep -E 'depth of the complete state graph' "$log" | tail -1 || true)"
  distinct="$(sed -nE 's/.* ([0-9]+) distinct states found.*/\1/p' "$log" | tail -1)"

  if [[ -z "$expect" ]]; then
    if [[ $rc -eq 0 ]] \
        && grep -q 'Model checking completed. No error has been found.' "$log" \
        && [[ "${distinct:-0}" -ge "$min" ]]; then
      echo "PASS  $cfg: no error ($stats; $depth; $((end - start)) s)"
      return
    fi
    echo "FAIL  $cfg: exit $rc, distinct ${distinct:-?} (min $min), expected no error" >&2
  elif [[ "$expect" == live ]]; then
    local property
    property="$(sed -n 's/^PROPERTY //p' "$here/$cfg")"
    if [[ $rc -eq 13 && "$property" =~ ^[A-Za-z]+$ ]] && ! grep -q INVARIANT "$here/$cfg" \
        && grep -q 'Temporal properties were violated' "$log"; then
      echo "PASS  $cfg: rejected on $property as expected ($stats; $((end - start)) s)"
      return
    fi
    echo "FAIL  $cfg: exit $rc, expected violation of ${property:-one property}" >&2
  else
    if [[ $rc -eq 12 ]] && grep -qE "^Error: Invariant ${expect} is violated\.$" "$log"; then
      echo "PASS  $cfg: rejected on $expect as expected ($stats; $depth; $((end - start)) s)"
      return
    fi
    echo "FAIL  $cfg: exit $rc, expected violation of $expect" >&2
  fi
  tail -40 "$log" >&2
  failures=$((failures + 1))
}

if [[ -z "${1:-}" || "${1:-}" == --router-only ]]; then
  spec="RouterPermits.tla"
  run_tlc RouterPermits_new.cfg pass:50
  run_tlc RouterPermits_global.cfg GlobalBound
  run_tlc RouterPermits_origin.cfg OriginBound
  run_tlc RouterPermits_leak.cfg Conserved
  run_tlc RouterPermits_requeue.cfg WaitOnce
  run_tlc RouterPermits_stuck.cfg live
  if [[ "${1:-}" == --router-only ]]; then
    exit "$failures"
  fi
fi

if [[ -z "${1:-}" || "${1:-}" == --pdf-only ]]; then
  spec="PdfChild.tla"
  run_tlc PdfChild_new.cfg pass:30
  run_tlc PdfChild_leak.cfg NoOrphan
  run_tlc PdfChild_early.cfg ValidOutput
  if [[ "${1:-}" == --pdf-only ]]; then
    exit "$failures"
  fi
fi

if [[ -z "${1:-}" || "${1:-}" == --browser-only ]]; then
  spec="BrowserTab.tla"
  run_tlc BrowserTab_new.cfg pass:15
  run_tlc BrowserTab_cancel.cfg NoOrphan
  run_tlc BrowserTab_attach.cfg NoOrphan
  run_tlc BrowserTab_hang.cfg live
  if [[ "${1:-}" == --browser-only ]]; then
    exit "$failures"
  fi
fi

if [[ -z "${1:-}" || "${1:-}" == --library-only ]]; then
  spec="LibraryPages.tla"
  run_tlc LibraryPages_new.cfg pass:50
  run_tlc LibraryPages_scope.cfg SameScope
  run_tlc LibraryPages_abort.cfg CommittedOnly
  run_tlc LibraryPages_version.cfg SameVersion
  run_tlc LibraryPages_late.cfg OwnPage
  run_tlc LibraryPages_hang.cfg live
  if [[ "${1:-}" == --library-only ]]; then
    exit "$failures"
  fi
fi

if [[ -z "${1:-}" || "${1:-}" == --import-only ]]; then
  spec="CorpusImport.tla"
  run_tlc CorpusImport_new.cfg pass:200
  run_tlc CorpusImport_noLock.cfg KeepImports
  run_tlc CorpusImport_stale.cfg KeepImports
  run_tlc CorpusImport_early.cfg NoDangling
  run_tlc CorpusImport_dropFirst.cfg NoDangling
  run_tlc CorpusImport_dropUnlocked.cfg NoDangling
  run_tlc CorpusImport_reuse.cfg MergeCurrent
  run_tlc CorpusImport_lockfile.cfg live
  if [[ "${1:-}" == --import-only ]]; then
    exit "$failures"
  fi
fi

if [[ "${1:-}" != --index-only ]]; then
  spec="McpCalls.tla"
  run_tlc McpCalls_new.cfg pass:100
  run_tlc McpCalls_late.cfg NoLateReply
  run_tlc McpCalls_reuse.cfg KeepReplacement
  run_tlc McpCalls_generation.cfg Fresh
  run_tlc McpCalls_drop.cfg Tracked
  run_tlc McpCalls_hang.cfg live
  run_tlc McpCalls_starve.cfg live
  if [[ "${1:-}" == --mcp-only ]]; then
    exit "$failures"
  fi
fi

spec="CacheIndex.tla"
run_tlc CacheIndex_new.cfg pass:500
run_tlc CacheIndex_noRollback.cfg Rollback
run_tlc CacheIndex_noHash.cfg LiveOnly
if [[ "${1:-}" == --index-only ]]; then
  exit "$failures"
fi
spec="MergeFetchDecide.tla"

# Design: must pass. The minimum distinct-state count catches a spec edit
# that silently shrinks the explored space.
run_tlc MergeFetchDecide.cfg pass:900000
run_tlc MergeFetchDecide_Gen.cfg pass:1000000
run_tlc MergeFetchDecide_GenNoGuard.cfg pass:650000
run_tlc MergeFetchDecide_SplitVeto.cfg pass:120000
run_tlc MergeFetchDecide_Rec3.cfg pass:2100000
if [[ "${TLA_FULL:-0}" == 1 ]]; then
  run_tlc MergeFetchDecide_Split.cfg pass:4800000
  run_tlc MergeFetchDecide_Undo2.cfg pass:6600000
  run_tlc MergeFetchDecide_PairVeto2.cfg pass:900000
  run_tlc MergeFetchDecide_RedoCycle.cfg pass:18000000
fi

# Seeded bugs: each must be rejected on the named invariant.
while read -r cfg inv; do
  run_tlc "MergeFetchDecide_Bug${cfg}.cfg" "$inv"
done <<'BUGS'
StaleSnapshotRoot EdgeFaithful
StaleSnapshotNoReadBack EdgeFaithful
StaleSnapshotOrphan NoOrphanWork
MergeOverwrite NoDecisionLost
MergeNoFind Forest
StoreRoot CursorImpliesEdges
StoreRootUndo EdgeFaithful
SplitCommit CursorImpliesEdges
CursorRegress CursorMonotonic
CandUnconditional NoDecisionLost
DecideRootOnly UndoCarriesDecision
UndoRestoresLoser UndoCarriesDecision
UndoNotLifo WinnerIsRoot
UndoInner NoDecisionLost
VetoRoots NoSpuriousVeto
VetoIgnored VetoHolds
AttachRoot EvidenceHolds
RedoOldRow WinnerIsRoot
StampOverwrite FreshIsNewest
GenNoGuard SupersededNoWrite
SplitBypass NoDecisionLost
SplitMarkNd UndoCarriesDecision
Rec3PairVeto VetoHolds
Rec3SkipLog VetoHolds
Rec3SkipPath VetoHolds
RedoUnchecked VetoHolds
BUGS

# Witnesses: the scenarios the invariants guard are reachable.
for w in NeedsDecision ResolvedSelfLoop SeedCandidateConflict CursorFull \
         Replay UndoCarried DependentMerge AttachNonRoot NoStateMerge Redo \
         Superseded StaleEdge Split SplitBlocked Rec3Veto Rec3Skip \
         RedoRefused RedoMany; do
  run_tlc "MergeFetchDecide_Witness${w}.cfg" "Never${w}"
done
run_tlc MergeFetchDecide_WitnessRec3Redo.cfg NeverRedo

if [[ $failures -ne 0 ]]; then
  echo "run.sh: $failures check(s) failed" >&2
  exit 1
fi
echo "run.sh: all checks passed"
