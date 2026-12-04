function a() { { let z = 9; z = 5; console.log("assign=" + z); } }
a();
function b() { { let z = 9; z += 1; console.log("cmpd=" + z); } }
b();
function c() { let z = 9; z += 1; console.log("fscope=" + z); }
c();
function d() { { let z = 9; z += 1; let w = z; console.log("viavar=" + w); } }
d();
function e() { let s = "a"; s += "b"; console.log("str=" + s); }
e();
function f() { { let s = "a"; s += "b"; console.log("blkstr=" + s); } }
f();