function f(v){ switch (v) { case "a": return "alpha"; case 1: return "one"; case 2: case 3: return "few"; default: return "other"; } }
console.log(f("a"), f(1), f(2), f(3), f(9));
