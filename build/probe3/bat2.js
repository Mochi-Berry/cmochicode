// battery 2: objects, arrays, strings, control
const o = [];
const P = (...a) => o.push(a.map(x => Array.isArray(x) ? "["+x.join(",")+"]" : typeof x === "object" && x !== null ? JSON.stringify(x) : String(x)).join(" "));

// try/catch/finally return value
function tcf() { try { return "tryval"; } catch (e) { return "c"; } finally { o.push("fin"); } }
P(tcf());

// array destructuring with defaults + rest
const [hd, ...tl] = [1, 2, 3];
P(hd, tl.length);
const { x = 5, y = 6 } = { x: 1 };
P(x, y);

// object rest in destructuring
const { a, ...rest } = { a: 1, b: 2, c: 3 };
P(a, Object.keys(rest).join(""));

// spread object into new
const merged = { ...{ p: 1 }, q: 2 };
P(merged);

// Array methods
P([5, 3, 8, 1].sort((a, b) => a - b).join(","));
P([1, 2, 3, 4].find(x => x > 2));
P([1, 2, 3].findIndex(x => x === 2));
P([1, 2, 3].some(x => x > 2), [1, 2].every(x => x > 0));
P([2, 4, 6].includes(4), [1, 2, 3].indexOf(3));
P([[1], [2, 3]].flat().join(","));
P([1, 2].flatMap(x => [x, x * 10]).join(","));

// String methods
P("a-b-c".split("-").join("+"));
P("Hello".replace("l", "L"));
P("aaa".replace(/a/g, "b"));
P("  trim  ".trim());
P("abcabc".indexOf("bc"), "xyz".startsWith("x"), "abc".endsWith("c"));
P("ABC".toLowerCase(), "xyz".toUpperCase());
P("a,b,,c".split(",").filter(x => x).join("|"));

// Math
P(Math.max(1, 5, 3), Math.min(4, 2, 8), Math.abs(-7));
P(Math.floor(3.7), Math.ceil(3.2), Math.round(3.5), Math.trunc(3.9));
P(Math.pow(2, 10), Math.sqrt(144), Math.sign(-3));

// Number/parse
P(parseInt("42px"), parseFloat("3.14abc"), Number("5"), String(42));
P((255).toString(16), (10).toString(2));

// Array from / fill / reverse
P(Array.from({ length: 3 }, (_, i) => i * 2).join(","));
P([1, 2, 3, 4].fill(0, 1, 3).join(","));
P([1, 2, 3].reverse().join(","));

// closures
const add = a => b => a + b;
P(add(10)(5));
const counter = () => { let c = 0; return () => ++c; };
const cnt = counter();
P(cnt(), cnt());

P("DONE");
console.log(o.join("\n"));