run() {
  printf 'var a=[3,1,2];\n%s\nconsole.log("R", %s);\n' "$2" "$3" > build/m.js
  ./cmochi.exe build/m.js -o build/m_c99.c >/dev/null 2>&1
  gcc -std=c99 -O2 -s -I runtime build/m_c99.c -o build/m_c99.exe -lm 2>/dev/null
  C=$(./build/m_c99.exe 2>&1|head -1)
  N=$(node build/m.js 2>&1|head -1)
  if [ "$C" = "$N" ]; then echo "OK   $1 => $N"; else echo "DIFF $1 | cmoc=$C | node=$N"; fi
}
run push 'a.push(9);' 'a.join("-")'
run pop 'a.pop();' 'a.join("-")'
run shift 'a.shift();' 'a.join("-")'
run unshift 'a.unshift(0);' 'a.join("-")'
run splice 'a.splice(1,1);' 'a.join("-")'
run slice 'var b=a.slice(1);' 'b.join("-")'
run concat 'var b=a.concat([9]);' 'b.join("-")'
run sort 'var b=a.slice(); b.sort();' 'b.join("-")'
run fill 'var b=a.slice(); b.fill(0);' 'b.join("-")'
run at 'var b=a.at(-1);' 'b'
run flat 'var b=[[1],[2]].flat();' 'b.join("-")'
run entries 'var e=Object.entries(a);' 'e.length'
run from 'var b=Array.from(a);' 'b.join("-")'
run isarr 'var r=Array.isArray(a);' 'r'
