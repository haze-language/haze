#!/bin/sh
set -eu

cmake --build build --target haze

mkdir -p benchmarks

for name in allocs fact; do
	# Build both programs once.  Hyperfine must time the programs themselves,
	# not the compiler (and `go run` would mostly time the go tool).
	./build/haze "benchmarks/${name}.hz" -release -o "benchmarks/${name}"
	go build -o "benchmarks/${name}_go" "benchmarks/${name}_go.go"

	hyperfine \
		--warmup 10 \
		--export-json "benchmarks/${name}.json" \
		"./benchmarks/${name}" \
		"./benchmarks/${name}_go"
done

cmake --build build --target check-benchmarks
