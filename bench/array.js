let a = []; for (let i = 0; i < 1000000; i++) a.push(i);
let sum = 0; for (let i = 0; i < a.length; i++) sum += a[i];
console.log(sum);
