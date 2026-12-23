#!/bin/bash
#
# Fetch the SingleStepTests 65816 suite (github.com/SingleStepTests/65816,
# MIT, Thomas Harte et al) for tests/test-cpu816.
#
# That's 512 files, two per opcode (<op>.e.json for emulation mode and
# <op>.n.json for native), about 2.7GB of JSON. They're kept gzipped,
# which is how test-cpu816 reads them. A file already here is skipped, so
# running this again finishes an interrupted fetch.
#
#   util/fetch-ss816.sh [destination]     (default tests/ss816)

set -o pipefail

DEST=${1:-tests/ss816}
BASE=https://raw.githubusercontent.com/SingleStepTests/65816/main/v1
JOBS=8

mkdir -p "$DEST" || exit 1

fetch_one() {
  f=$1
  out="$DEST/$f.gz"
  if [ -s "$out" ]; then
    return 0
  fi
  if curl -fsSL --retry 3 --max-time 600 "$BASE/$f" | gzip -6 > "$out.tmp"; then
    mv "$out.tmp" "$out"
    echo "got $f"
  else
    rm -f "$out.tmp"
    echo "FAILED $f" >&2
    return 1
  fi
}
export -f fetch_one
export DEST BASE

for i in $(seq 0 255); do
  for m in e n; do
    printf '%02x.%s.json\n' $i $m
  done
done | xargs -P $JOBS -n 1 bash -c 'fetch_one "$0"'
status=$?

count=$(ls "$DEST"/*.json.gz 2>/dev/null | wc -l | tr -d ' ')
echo "$count of 512 files in $DEST"
if [ "$status" -ne 0 ] || [ "$count" -ne 512 ]; then
  echo "fetch incomplete; run it again to pick up the rest" >&2
  exit 1
fi
exit 0
