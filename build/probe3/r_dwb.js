function f() {
  { let a = 10, s = "hi"; let t = 0; for (let k = 0; k < a; k++) t += k; console.log(s + t); }
  return 5;
}
console.log(f());
function g() {
  let z = 0;
  { let z = 99; z += 1; console.log("inner " + z); }
  console.log("outer " + z);
}
g();