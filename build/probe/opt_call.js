const o = { f(){ return "called"; }, g: null };
console.log(o.f?.());
console.log(o.g?.());
console.log(o.missing?.());
const arr = [1, 2, 3];
console.log(arr[1]?.toFixed ? "has" : "no");
