function make_counter() {
    let count = 0;
    return function () { count = count + 1; return count; };
}
var c = make_counter();
console.log(c(), c(), c());
var c2 = make_counter();
console.log(c2(), c2());
var adders = [];
for (var i = 0; i < 3; i++) { adders.push(function (x) { return x + i; }); }
console.log(adders[0](10), adders[1](10), adders[2](10));
var label = "global";
var gl = () => label + "!";
console.log(gl());
function outer(y) {
    return function (z) {
        return function (w) { return y + z + w; };
    };
}
console.log(outer(1)(2)(3));
