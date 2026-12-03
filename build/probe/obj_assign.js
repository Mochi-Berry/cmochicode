
const a = { x: 1, y: 2 };
const b = { y: 3, z: 4 };
const c = Object.assign({}, a, b);
console.log(c.x, c.y, c.z);
