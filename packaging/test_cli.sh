#!/usr/bin/env bash
# End-to-end CLI test for the host OS:
#   apex new -> apex build -> apex run (offscreen capture) -> apex check
# for the 2D, 3D and empty templates. Each template must finish in under
# 5 minutes. Works on Linux, macOS and Windows (Git Bash / MSYS2).
#
#   ./packaging/test_cli.sh [path/to/apex] [template ...]
#
# Without arguments, uses build/apex (or build/apex.exe) and runs all three
# templates. Set APEX_ROOT if the engine source is not this checkout.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APEX="${1:-$ROOT/build/apex}"
if [ ! -x "$APEX" ] && [ -x "$APEX.exe" ]; then
  APEX="$APEX.exe"
fi
if [ ! -x "$APEX" ]; then
  echo "apex binary not found: $APEX (build the project first)" >&2
  exit 1
fi
if [ "$#" -gt 0 ]; then
  shift
fi
if [ "$#" -gt 0 ]; then
  TEMPLATES=("$@")
else
  TEMPLATES=(2d 3d empty)
fi

TMP="${TMPDIR:-/tmp}/apex-e2e-$$"
mkdir -p "$TMP"
# Git Bash/MSYS2: native Windows paths for APEX_ROOT and APEX_SHOT, since
# the native engine does not understand POSIX paths.
if command -v cygpath >/dev/null 2>&1; then
  TMP="$(cygpath -m "$(dirname "$TMP")")/$(basename "$TMP")"
  ROOT="$(cygpath -m "$ROOT")"
fi
trap 'rm -rf "$TMP"' EXIT

export APEX_ROOT="${APEX_ROOT:-$ROOT}"
export APEX_RENDERER="${APEX_RENDERER:-cpu}"
export APEX_OFFSCREEN=1

status=0
for template in "${TEMPLATES[@]}"; do
  name="e2e_${template}"
  project="$TMP/$name"
  SECONDS=0
  echo "== $name (template $template)"
  if ! "$APEX" new "$name" --template "$template" --dir "$TMP" --json >"$TMP/new_$template.json"; then
    echo "FAIL new $template" >&2
    status=1
    continue
  fi
  if ! "$APEX" build "$project" --json >"$TMP/build_$template.json"; then
    echo "FAIL build $template" >&2
    cat "$TMP/build_$template.json" >&2 || true
    status=1
    continue
  fi
  shot="$TMP/$template.bmp"
  if ! APEX_SHOT="$shot" APEX_SHOT_FRAMES=6 "$APEX" run "$project" --json \
      >"$TMP/run_$template.json"; then
    echo "FAIL run $template" >&2
    status=1
    continue
  fi
  if [ ! -s "$shot" ]; then
    echo "FAIL capture $template: $shot is missing or empty" >&2
    status=1
    continue
  fi
  if ! "$APEX" check "$project" --json >"$TMP/check_$template.json"; then
    echo "FAIL check $template" >&2
    status=1
    continue
  fi
  elapsed=$SECONDS
  if [ "$elapsed" -ge 300 ]; then
    echo "FAIL $template: ${elapsed}s >= 300s" >&2
    status=1
    continue
  fi
  echo "OK   $template: new+build+run+check in ${elapsed}s"
done

if [ "$status" -eq 0 ]; then
  echo "apex CLI end-to-end: all templates ok"
fi
exit "$status"
