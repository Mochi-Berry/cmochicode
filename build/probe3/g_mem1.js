const o = { v: 1 };
console.log("plain=" + o.v);
const p = { w: 2 };
console.log("noassign=" + p.w);
const q = { u: 3 };
q.u += 4;
console.log("after=" + q.u);