#!/bin/sh
set -eu

cmake --build build --target haze

mkdir -p benchmarks

for name in strings sieve arith matrix sort primes fib_iter calls fib allocs fact maps; do
	./build/haze "benchmarks/${name}.hz" -release "-o:benchmarks/${name}"
	go build -o "benchmarks/${name}_go" "benchmarks/${name}_go.go"

	hyperfine \
		--warmup 10 \
		--export-json "benchmarks/${name}.json" \
		"./benchmarks/${name}" \
		"./benchmarks/${name}_go"
done

cmake --build build --target check-benchmarks
