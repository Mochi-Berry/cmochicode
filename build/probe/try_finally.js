function f(){ try { return "try"; } finally { console.log("finally-ran"); } }
console.log(f());
let log = [];
try { try { throw new Error("inner"); } finally { log.push("f1"); } } catch (e) { log.push("caught:" + e.message); } finally { log.push("f2"); }
console.log(log.join(","));
