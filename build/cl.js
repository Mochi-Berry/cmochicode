var make = function (n) {
    var count = n;
    return function () {
        count = count + 1;
        return count;
    };
};
var c = make(10);
console.log("c1", c(), c());
var d = make(100);
console.log("c2", c(), d());

var arr = [];
for (var i = 0; i < 3; i++) {
    arr.push(function () { return i * 10; });
}
console.log("closures", arr[0](), arr[1](), arr[2]());

var x = 5;
var f = () => x + 1;
console.log("arrow", f());

var counter = 0;
var inc = () => { counter++; return counter; };
console.log("inc", inc(), inc(), counter);
