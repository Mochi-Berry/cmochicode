function level3() { throw "l3"; }
function level2() { level3(); }
function level1() { level2(); }
try { level1(); } catch (e) { console.log("through-3-frames", e); }
function loopThrow() {
    var total = 0;
    for (var i = 0; i < 4; i++) {
        try { if (i === 2) { throw "loop" + i; } total += i; } catch (e) { total += 100; }
    }
    return total;
}
console.log("loop", loopThrow());
function finallyLike() {
    var log = "";
    try { try { throw "x"; } catch (e) { log = log + "c:" + e + ";"; } } catch (e) { }
    return log + "done";
}
console.log(finallyLike());
var u = 0;
try { u = u + 1; } catch (e) { }
console.log("no-throw", u);
