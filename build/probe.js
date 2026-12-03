function mk() { return { x: 1, y: 2 }; }
var c = { a: 0, ...mk() };
console.log("spread", c.x, c.y);
