var o2 = { x: 1, label: "hi" };
var m = { ...o2, y: 2 };
console.log("m", m.x, m.y, m.label);
var n2 = { ...o2 };
console.log("n2", n2.x, n2.label);
