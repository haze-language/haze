#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"

cc_bin="build/haze"
self_bin="build/haze2"
export QBE=/definitely/not/qbe

cmake -S . -B build >/dev/null
cmake --build build --target haze >/dev/null

"$cc_bin" haze2/main.hz "-o:$self_bin" -L:build -l:qbe

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

run_capture() {
	bin=$1
	path=$2
	color=$3
	out=$4
	err=$5
	if [ "$color" = 1 ]; then
		HAZE_TEST_COLOR=1 "$bin" test "$path" >"$out" 2>"$err"
	else
		"$bin" test "$path" >"$out" 2>"$err"
	fi
}

compare_outputs() {
	label=$1
	cpp_out=$2
	cpp_err=$3
	self_out=$4
	self_err=$5
	ok=1
	if ! cmp -s "$cpp_out" "$self_out"; then
		echo "FAIL: $label stdout differs"
		diff -u "$cpp_out" "$self_out" || true
		ok=0
	fi
	if ! cmp -s "$cpp_err" "$self_err"; then
		echo "FAIL: $label stderr differs"
		diff -u "$cpp_err" "$self_err" || true
		ok=0
	fi
	[ "$ok" = 1 ]
}

check_suite() {
	file=$1
	set +e
	run_capture "$cc_bin" "$file" 0 "$tmp/cc.out" "$tmp/cc.err"
	cc_rc=$?
	run_capture "$self_bin" "$file" 0 "$tmp/self.out" "$tmp/self.err"
	self_rc=$?
	set -e
	if [ "$cc_rc" -ne "$self_rc" ]; then
		echo "FAIL: $file exit status $cc_rc != $self_rc"
		return 1
	fi
	if ! compare_outputs "$file" "$tmp/cc.out" "$tmp/cc.err" "$tmp/self.out" "$tmp/self.err"; then
		return 1
	fi
	if [ "$cc_rc" -ne 0 ]; then
		echo "FAIL: $file test suite failed"
		return 1
	fi
	echo "ok: $file"
}

for suite in \
	haze2/syntax/token.hz \
	haze2/support/source.hz \
	haze2/syntax/lexer.hz
do
	check_suite "$suite"
done

cat >"$tmp/pass.hz" <<'EOF'
fn add(a i32, b i32) i32 => a + b

test "adds numbers" {
    assert add(2, 3) == 5
}

test "keeps lists" {
    const values = [1, 2, 3]
    assert values.len == 3
}
EOF

cat >"$tmp/fail.hz" <<'EOF'
test "fails" {
    assert 1 == 2
}
EOF

for fixture in pass fail; do
	for color in 0 1; do
		set +e
		run_capture "$cc_bin" "$tmp/$fixture.hz" "$color" "$tmp/cc.out" "$tmp/cc.err"
		cc_rc=$?
		run_capture "$self_bin" "$tmp/$fixture.hz" "$color" "$tmp/self.out" "$tmp/self.err"
		self_rc=$?
		set -e
		if [ "$cc_rc" -ne "$self_rc" ]; then
			echo "FAIL: $fixture (color=$color) exit status $cc_rc != $self_rc"
			exit 1
		fi
		compare_outputs "$fixture (color=$color)" "$tmp/cc.out" "$tmp/cc.err" "$tmp/self.out" "$tmp/self.err"
	done
done

echo "self-hosted compiler tests passed"
