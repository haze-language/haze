#!/usr/bin/env bash
# Compile every benchmark with both collector modes and compare them with
# hyperfine.  Results are written as JSON under $OUT (default: /tmp).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${BUILD:-$root/build}"
out="${OUT:-/tmp/haze-immix-bench}"
runs="${RUNS:-10}"

mkdir -p "$out"

for src in "$root"/benchmarks/*.hz; do
    name="$(basename "$src" .hz)"
    echo "== $name"
    for mode in real ms; do
        "$build/haze" build "$src" "-immix:$mode" -o "$out/${name}_$mode" \
            "-runtime:$build/libhazert.a" "-L:$build" -l:qbe
    done
    hyperfine --shell=none --warmup 5 --runs "$runs" \
        -n real "$out/${name}_real" \
        -n ms "$out/${name}_ms" \
        --export-json "$out/${name}.json"
done
