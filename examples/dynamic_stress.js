// dynamic_stress.js — dynamic typing with NO unsafe coercion.
// Dyn Int/Float/Bool/Str/Null/Undef self-typed, dynamic key lookup,
// dynamic method dispatch, dynamic arithmetic with undefined guessing.
function dtype(v) {
    if (v === undefined) return "undef";
    if (v === null) return "null";
    if (typeof v === "boolean") return "bool";
    if (typeof v === "number") {
        return Math.floor(v) === v ? "int" : "float";
    }
    if (typeof v === "string") return "str";
    if (typeof v === "function") return "fn";
    if (typeof v === "object") return "obj";
    return "unknown";
}

var o = { a: 1, b: "x", c: true, d: 1.5, e: null, f: undefined };
console.log("dtype(a)", dtype(o.a), "int");
console.log("dtype(b)", dtype(o.b), "str");
console.log("dtype(c)", dtype(o.c), "bool");
console.log("dtype(d)", dtype(o.d), "float");
console.log("dtype(e)", dtype(o.e), "null");
console.log("dtype(f)", dtype(o.f), "undef");
console.log("dtype(3.0)", dtype(3.0), "int");
console.log("dtype(3.5)", dtype(3.5), "float");
console.log("dtype({})", dtype({}), "obj");
console.log("typeof-mixed", typeof 1, typeof "s", typeof true, typeof undefined, typeof null);

// ---- dynamic key lookup (obj["key"], obj[k + s]) ----
var k = "aa";
var wo = { aa: 1, "a-b": 2, "": 3, "0": 4, "xx zz": 5 };
console.log("key literal-string", wo["aa"], 1);
console.log("key ident concat", wo[k + "a"], undefined); // k="aa" -> key "aaa" is absent
console.log("key hyphen", wo["a-b"], 2);
console.log("key empty", wo[""], 3);
console.log("key numeric-string", wo["0"], 4);
console.log("key space", wo["xx zz"], 5);
var v1 = wo[k];
console.log("key var copy", v1, 1);

// ---- dynamic method dispatch (obj[f], obj[m](args)) ----
var holder = {
    greet: function (n) { return "hi " + n; },
    twice: function (n) { return n * 2; },
};
var which = "greet";
console.log("dyn-method", holder[which]("bob"), "hi bob");
which = "twice";
console.log("dyn-method-2", holder[which](21), 42);
// dynamic method on a built-in type
var s = "Hello World";
var m = "toUpperCase";
console.log("dyn-string-method", s[m](), "HELLO WORLD");
m = "toLowerCase";
console.log("dyn-string-method-2", s[m](), "hello world");

// ---- dynamic arithmetic with undefined guessing ----
console.log("undef math u+1", (undefined + 1), "NaN");
console.log("undef mul u*2", (undefined * 2), "NaN");
console.log("undef sub 5-u", (5 - undefined), "NaN");
console.log("undef div 5/u", (5 / undefined), "NaN");
console.log("undef in string u+'x'", (undefined + "x"), "undefinedx");
console.log("undef str 'x'+u", ("x" + undefined), "xundefined");
console.log("null math n+1 null");
var u = undefined;
console.log("u*2 again", u * 2, "NaN");
console.log("u recov", (u = 5) * 2, 10);
console.log("bool sum", true + 1, 2);
console.log("null cmp null===null true");
console.log("undef===undef true");

// ---- dynamic getter/setter on a class with dynamic field name ----
class Box {
    constructor(v) { this._v = v; }
    get value() { return this._v; }
    set value(x) { this._v = x * 2; }
}
var bx = new Box(5);
console.log("getter", bx.value, 5);
bx.value = 21;
console.log("setter", bx.value, 42);
var field = "value";
console.log("dyn prop", bx[field], 42);