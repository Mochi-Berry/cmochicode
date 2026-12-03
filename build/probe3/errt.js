try { throw new Error("inner"); } catch (e) { console.log(e.message, e.name); }
let a = []; a.push("x"); console.log(a.join(",")); let b = ["p"]; console.log(b.join(","));
