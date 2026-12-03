function f1(x) {
    if (x < 0) { throw "negative"; }
    return x * 2;
}
try {
    console.log("f1", f1(5));
    console.log("f1", f1(-1));
    console.log("after-throw-not-reached");
} catch (e) {
    console.log("caught", e);
}
console.log("continue", 1);
try {
    throw "uncaught-check";
} catch (e) {
    console.log("caught2", e);
}
function g() { try { throw "inner"; } catch (e) { return "g-caught-" + e; } return "no"; }
console.log(g());
