const o = { get v(){ return 2; }, set v(x){ this._x = x * 2; } };
console.log(o.v);
o.v = 5;
console.log(o.v);
