console.log(typeof 1, typeof "s", typeof true, typeof undefined, typeof null, typeof {}, typeof [], typeof function(){});
const o = { a: 1 };
console.log("a" in o, "b" in o);
class C {}; console.log(new C() instanceof C);
