#!/bin/sh

cmake -S . -B build
ctest --test-dir build --output-on-failure -j4
