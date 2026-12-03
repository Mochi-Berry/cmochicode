#!/bin/bash
# Run every example exe and compare against real Node output (CRLF normalised).
set -u
cd /e/cmochicode
mkdir -p build/out
pass=0; fail=0; skipped=0
for f in examples/*.js; do
  name=$(basename "$f" .js)
  exe="build/$name.exe"
  [ -x "$exe" ] || continue
  case "$name" in ffi*|native*|promote*|eval*) skipped=$((skipped+1)); continue;; esac
  tr -d '\015' < <("./$exe" 2>"build/out/$name.mb.err") > "build/out/$name.mb.txt"
  tr -d '\015' < <(timeout 15 node "$f" 2>"build/out/$name.node.err") > "build/out/$name.node.txt"
  if diff -q "build/out/$name.mb.txt" "build/out/$name.node.txt" >/dev/null 2>&1; then
    pass=$((pass+1))
  else
    fail=$((fail+1)); echo "DIFF: $name"
  fi
done
echo "pass=$pass fail=$fail skipped=$skipped"
