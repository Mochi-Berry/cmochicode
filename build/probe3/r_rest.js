function mylog(...a) { console.log(a.length + ":" + a.join(",")); }
mylog(1, 2, 3);
function sum(...n) { let t = 0; for (let x of n) t += x; return t; }
console.log(sum(1, 2, 3, 4));