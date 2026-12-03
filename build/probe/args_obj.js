function f(){ return arguments.length + ":" + arguments[0] + "," + arguments[1]; }
console.log(f(1, 2, 3));
function g(){ let s = 0; for (let i = 0; i < arguments.length; i++) s += arguments[i]; return s; }
console.log(g(1, 2, 3, 4));
