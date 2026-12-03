class Animal { constructor(n){ this.n = n; } speak(){ return this.n + " makes a sound"; } }
class Dog extends Animal { constructor(n){ super(n); this.kind = "dog"; } speak(){ return "Woof from " + super.speak(); } }
const d = new Dog("Rex");
console.log(d.n, d.kind);
console.log(d.speak());
console.log(d instanceof Animal, d instanceof Dog);
