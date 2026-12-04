function g() {
  let acc = "";
  for (let i = 0; i < 3; i++) acc += i;
  console.log("acc1=" + acc);
  let n = 0; n += 5; console.log("n1=" + n);
  acc = "s" + n; console.log("acc2=" + acc);
  return acc;
}
console.log(g());
let z = 0; z += 2; console.log("top=" + z);
const o = { v: 1 }; o.v += 4; console.log("obj=" + o.v);