#!/usr/bin/env bash
# Prints the Forgent3D link that opens a model of this folder, ready to edit.
#
#   ./models/forgent3d_link.sh models/crate.scad
#   https://app.forgent3d.com/scad#code=...
#
# The code travels in the URL fragment, so nothing is sent to a server: the page
# reads it in the browser, shows the part and exports the STL.
set -euo pipefail

FILE="${1:-models/crate.scad}"
if [ ! -f "$FILE" ]; then
  echo "usage: $0 <model.scad>" >&2
  exit 1
fi

# tr, not base64 -w0: the -w option does not exist on macOS.
ENCODED="$(base64 < "$FILE" | tr -d '\n')"
printf 'https://app.forgent3d.com/scad#code=%s\n' "$ENCODED"
