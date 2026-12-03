var o = { a: 1, b: "x" };
o["newkey"] = 5;
console.log("in-static", "a" in o);
console.log("in-map", "newkey" in o);
console.log("in-missing", "zzz" in o);
console.log("values", Object.values(o).join(","));
console.log("keys", Object.keys(o).join(","));
