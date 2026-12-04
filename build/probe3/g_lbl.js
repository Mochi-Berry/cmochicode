// label continue + compound assign interaction
let s = 0;
outer: for (let i = 0; i < 3; i++) {
  for (let j = 0; j < 3; j++) {
    if (j === 1) continue outer;
    s += i * 10 + j;
  }
}
console.log(s);

// same without the label (control)
let t = 0;
for (let i = 0; i < 3; i++) {
  for (let j = 0; j < 3; j++) {
    t += i * 10 + j;
  }
}
console.log(t);