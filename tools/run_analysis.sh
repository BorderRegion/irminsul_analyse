#!/usr/bin/env bash
set -euo pipefail

ROOT="${1:-ledger-irminsul}"
OUT="${2:-analysis-output}"

mkdir -p build "$OUT"
g++ -O3 -march=native -std=c++20 -DNDEBUG -Wall -Wextra -Wpedantic \
  tools/irminsul_scan.cpp -o build/irminsul_scan

/usr/bin/time -v build/irminsul_scan "$ROOT" "$OUT" 2>"$OUT/scan.log"

if command -v zstd >/dev/null 2>&1; then
  printf 'segment,level,raw_bytes,compressed_bytes,ratio,seconds\n' >"$OUT/compression_sample.csv"
  mapfile -t segments < <(find "$ROOT/actions" -maxdepth 1 -type f -name 'actions-*.lfda' | sort)
  if ((${#segments[@]} > 0)); then
    picks=("${segments[0]}" "${segments[${#segments[@]}/2]}" "${segments[${#segments[@]}-1]}")
    for file in "${picks[@]}"; do
      raw=$(stat -c %s "$file")
      for level in 1 6; do
        start=$(date +%s%N)
        compressed=$(zstd -q -"$level" -c "$file" | wc -c)
        finish=$(date +%s%N)
        awk -v f="$(basename "$file")" -v l="$level" -v r="$raw" -v c="$compressed" -v ns="$((finish-start))" \
          'BEGIN { printf "%s,%d,%d,%d,%.8f,%.3f\n", f, l, r, c, c/r, ns/1e9 }' >>"$OUT/compression_sample.csv"
      done
    done
  fi
fi

python3 tools/summarize_analysis.py "$OUT"
