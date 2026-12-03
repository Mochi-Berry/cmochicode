function deep(n) { if (n === 0) { throw "deep-boom"; } deep(n - 1); }
try { deep(4); console.log("unreach"); } catch (e) { console.log("caught-top", e); }
function withRet(x) { try { if (x) { return "ret-from-try"; } return "ret-fallthrough"; } catch (e) { return "ret-from-catch"; } }
console.log(withRet(true));
function afterThrow() { try { throw "a"; } catch (e) { } try { throw "b"; } catch (e) { console.log("second", e); } return "ok"; }
console.log(afterThrow());
var t = 0;
try { try { throw "nested"; } catch (e) { t = 1; console.log("inner", e); throw e; } } catch (e2) { console.log("outer", e2, "inner-ran", t); }
