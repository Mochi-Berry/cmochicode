var o = { a: 1, b: "x" };
o["newkey"] = 5;
o["other"] = "s";
console.log("keys", Object.keys(o).join(","));
console.log("len", Object.keys(o).length);
var e = { i: 1 };
console.log("plain", Object.keys(e).join("|"));
