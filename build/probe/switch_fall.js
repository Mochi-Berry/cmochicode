function cls(n){ let r = []; switch (n) { case 1: r.push("one"); case 2: r.push("two"); break; case 3: r.push("three"); default: r.push("other"); } return r.join("-"); }
console.log(cls(1), cls(2), cls(3), cls(9));
console.log((() => { switch ("a") { case "a": return "matched"; } })());
