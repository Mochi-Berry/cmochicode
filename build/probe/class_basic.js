
class Animal {
  constructor(name) { this.name = name; }
  speak() { return this.name + "speak"; }
}
class Dog extends Animal {
  speak() { return this.name + "woof"; }
}
console.log(new Dog("rex").speak());
