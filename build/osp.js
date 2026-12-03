function pick(c) { if (c) { return { a: 1 }; } return { a: 2 }; }
var src = pick(true);
var m = { ...src, y: 5 };
console.log("y", m.y);
