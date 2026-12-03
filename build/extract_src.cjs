const fs = require('fs');
const t = fs.readFileSync('mochi_modules/test_native.mjs', 'utf8');
const marker = 'const src = ';
const i = t.indexOf(marker) + marker.length + 1; /* skip opening backtick */
const j = t.indexOf('\n`;', i);
/* inner template literals are escaped inside the outer backtick string */
fs.writeFileSync('/tmp/mod_src.js', t.slice(i, j).replace(/\\\$/g, '$').replace(/\\`/g, '`'));
console.log('extracted ' + (j - i) + ' chars');