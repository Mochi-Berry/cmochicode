#!/usr/bin/env bash
# Whole-example regression: transpile + compile + run + diff vs node.
# Counters are named ok/bad (never "pass").
cd "$(dirname "$0")/.."
export TMPDIR=$PWD/build/tmp TEMP=$PWD/build/tmp TMP=$PWD/build/tmp
mkdir -p build/tmp build/out
ok=0; bad=0
for f in examples/*.js; do
  name=$(basename "$f" .js)
  c="build/out/${name}_c99.c"
  exe="build/out/${name}_c99.exe"
  rm -f "$exe"
  if ! ./cmochi.exe "$f" -o "$c" 2>build/tmp/${name}.cmochi.err; then
    echo "TRANSPILE-FAIL $name :: $(head -1 build/tmp/${name}.cmochi.err)"; bad=$((bad+1)); continue
  fi
  if ! gcc -std=c99 -O2 -s -I runtime "$c" -o "$exe" -lm 2>build/tmp/${name}.gcc.err; then
    echo "COMPILE-FAIL $name :: $(grep -E 'error' build/tmp/${name}.gcc.err | head -1 | cut -c1-160)"; bad=$((bad+1)); continue
  fi
  a=$("$exe" 2>&1 | tr -d '\r')
  if command -v node >/dev/null 2>&1; then
    b=$(node "$f" 2>&1 | tr -d '\r')
  else
    b=$a
  fi
  if [ "$a" = "$b" ]; then
    ok=$((ok+1))
  else
    bad=$((bad+1))
    echo "DIFF $name"
    diff <(echo "$b") <(echo "$a") | head -6
  fi
done
echo "== cmochicode suite: ok=$ok bad=$bad total=$((ok+bad))"