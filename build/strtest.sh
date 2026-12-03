run() {
  printf 'var s=%s;\nconsole.log("R", %s);\n' "$2" "$3" > build/s.js
  ./cmochi.exe build/s.js -o build/s_c99.c >/dev/null 2>&1
  gcc -std=c99 -O2 -s -I runtime build/s_c99.c -o build/s_c99.exe -lm 2>/dev/null || { echo "CFAIL $1"; return; }
  C=$(./build/s_c99.exe 2>&1|head -1); N=$(node build/s.js 2>&1|head -1)
  if [ "$C" = "$N" ]; then echo "OK   $1 => $N"; else echo "DIFF $1 | cmoc=$C | node=$N"; fi
}
run trim '"  hi  "' 's.trim()'
run upper '"hi"' 's.toUpperCase()'
run lower '"HI"' 's.toLowerCase()'
run split '"a,b,c"' 's.split(",").join("-")'
run split2 '"a,b,c"' 's.split(",").length'
run replace '"aaa"' 's.replace("a","b")'
run replall '"aaa"' 's.replaceAll("a","b")'
run pad '"5"' 's.padStart(3,"0")'
run padend '"5"' 's.padEnd(3,"0")'
run repeat '"ab"' 's.repeat(2)'
run starts '"abc"' 's.startsWith("a")'
run ends '"abc"' 's.endsWith("c")'
run includes '"abc"' 's.includes("b")'
run slice '"abcdef"' 's.slice(1,3)'
run sliceneg '"abcdef"' 's.slice(-2)'
run index '"abc"' 's.indexOf("c")'
run lastindex '"abab"' 's.lastIndexOf("b")'
run charat '"abc"' 's.charAt(1)'
run charcode '"A"' 's.charCodeAt(0)'
run concatstr '"a"' 's.concat("b","c")'
run substr '"abcdef"' 's.substr(2,3)'
run substring '"abcdef"' 's.substring(2,4)'
run at '"abc"' 's.at(-1)'
run splitlimit '"a,b,c"' 's.split(",",2).join("-")'
run upperre '"aBc"' 's.toUpperCase().toLowerCase()'