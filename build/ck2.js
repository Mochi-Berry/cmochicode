const k = "dyn";
const o = { a: 1 };
console.log(o["a" + ""]);        // concat literal
const o2 = { [k]: 42 };          // computed literal key from const var
console.log(o2.dyn);
console.log(o2["dyn"]);
