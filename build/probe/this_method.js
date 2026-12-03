const o = { v: 5, get2(){ return this.v; }, bump(){ this.v = this.v + 1; return this.v; } };
console.log(o.get2());
o.bump();
console.log(o.get2());
console.log(JSON.stringify(o));