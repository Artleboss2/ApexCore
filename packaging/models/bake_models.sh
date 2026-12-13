#!/usr/bin/env bash
# Bakes every model of models/ into the engine geometry header.
#
#   ./packaging/models/bake_models.sh
#
# A model is an STL exported from Forgent3D (see models/README.md). The script
# compiles the baker (packaging/models/bake.cpp, no dependency), runs it on the
# prop named here and writes src/renderer/prop_mesh.h, which mesh.cpp includes.
# Without that header the engine still builds: MeshId::Prop then has no triangle
# and nothing is drawn.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HERE="$(cd "$(dirname "$0")" && pwd)"
CXX="${CXX:-g++}"

MODEL="${1:-$ROOT/models/crate.stl}"
OUT="$ROOT/src/renderer/prop_mesh.h"

if [ ! -f "$MODEL" ]; then
  echo "missing model: $MODEL" >&2
  echo "export it from Forgent3D first, see models/README.md" >&2
  exit 1
fi

"$CXX" -std=c++20 -O2 -o "$ROOT/build/bake-models" "$HERE/bake.cpp"
"$ROOT/build/bake-models" "$MODEL" "$OUT"
rm -f "$ROOT/build/bake-models"
echo "wrote $OUT"
