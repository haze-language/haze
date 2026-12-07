#!/bin/sh
set -eu

cmake -S . -B build
cmake --build build --target benchmarks-report
cmake --build build --target check-benchmarks
