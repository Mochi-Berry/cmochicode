class Temp { constructor(c){ this._c = c; } get celsius(){ return this._c; } set celsius(v){ this._c = v; } get fahrenheit(){ return this._c * 9/5 + 32; } }
const t = new Temp(25);
console.log(t.celsius, t.fahrenheit);
t.celsius = 40;
console.log(t.celsius, t.fahrenheit);
const o = { _v: 1, get v(){ return this._v; }, set v(x){ this._v = x * 2; } };
console.log(o.v); o.v = 21; console.log(o.v);
