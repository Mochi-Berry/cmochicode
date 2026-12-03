class A { constructor(x){ this.x=x; this.l="a"+x; } get(){ return this.x; } name(){ return this.l; } }
var a = new A(5);
console.log(a.name());
console.log("n", a.get(), a.name());
