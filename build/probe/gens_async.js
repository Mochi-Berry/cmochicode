function* g(){ yield 1; yield 2; yield 3; }
const it = g();
console.log(it.next().value, it.next().value);
async function f(){ return 42; }
f().then(v => console.log("async", v));
