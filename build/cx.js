var make = function (n) {
    var count = n;
    return function () {
        count = count + 1;
        return count;
    };
};
var c = make(10);
console.log(c(), c());
var f = () => x + 1;
