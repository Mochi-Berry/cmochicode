#!/usr/bin/env bash
# Probe runner: transpile + compile + run + diff vs node for build/probe/*.js.
# Counters named ok/bad (never "pass").
cd "$(dirname "$0")/.."
export TMPDIR=$PWD/build/tmp TEMP=$PWD/build/tmp TMP=$PWD/build/tmp
mkdir -p build/tmp build/out
ok=0; bad=0
for f in build/probe/*.js; do
  name=$(basename "$f" .js)
  c="build/out/${name}_c99.c"
  exe="build/out/${name}_c99.exe"
  rm -f "$exe"
  if ! ./cmochi.exe "$f" -o "$c" 2>build/tmp/${name}.cmochi.err; then
    echo "TRANSPILE-FAIL $name :: $(head -1 build/tmp/${name}.cmochi.err | tr -d '\r' | cut -c1-150)"; bad=$((bad+1)); continue
  fi
  if ! gcc -std=c99 -O2 -s -I runtime "$c" -o "$exe" -lm 2>build/tmp/${name}.gcc.err; then
    echo "COMPILE-FAIL $name :: $(grep -E 'error' build/tmp/${name}.gcc.err | head -1 | tr -d '\r' | cut -c1-150)"; bad=$((bad+1)); continue
  fi
  a=$("$exe" 2>&1 | tr -d '\r')
  b=$(node "$f" 2>&1 | tr -d '\r')
  if [ "$a" = "$b" ]; then
    ok=$((ok+1))
  else
    bad=$((bad+1))
    echo "DIFF $name"
    echo "  node : $b" | cut -c1-200
    echo "  c99  : $a" | cut -c1-200
  fi
done
echo "== probes: ok=$ok bad=$bad total=$((ok+bad))"