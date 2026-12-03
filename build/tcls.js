class A { constructor(x) { this.x = x; this.tag = "A"; } get() { return this.x; } tagOf() { return this.tag; } add(y) { return this.x + y; } }
var a = new A(5);
console.log("class", a.get(), a.tagOf(), a.add(3));
class B { constructor(n) { this.n = n; } }
var b = new B(9);
console.log("b", b.n);
