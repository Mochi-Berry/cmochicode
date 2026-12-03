// Dynamic-soundness stress BATCH 2 — deeper mixed-array + type-edge cases.
// Every line must be byte-identical with `node examples/dynamic_soundness2.js`.
function plog(...a) { console.log(...a); }

// --- mixed arrays: reduce / forEach / find / sort / splice / join ---
var mx = [1, "two", 3, "four", 5];
plog("m1", mx.reduce((a, b) => a + b));
plog("m2", mx.reduce((a, b) => typeof b === "number" ? a + b : a));
var seen = [];
mx.forEach(x => seen.push(typeof x));
plog("m3", seen.join(","));
plog("m4", mx.find(x => typeof x === "string"));
plog("m5", mx.findIndex(x => typeof x === "number" && x > 2));
plog("m6", mx.filter(x => typeof x === "number").join("|"));
var sorted = [30, "b", 2, "a", 1].sort();
plog("m7", sorted.join(","));
var sp = [10, "x", 20, "y", 30];
var cut = sp.splice(1, 2, "ins1", "ins2");
plog("m8", cut.join("/"), sp.join("/"));
plog("m9", mx.slice(1, 3).join("::"));
plog("m10", [1, "two"].concat(["three", 4]).join("."));

// --- nested arrays & mixed reads ---
var nest = [[1, 2], [3, "four"], "end"];
plog("n1", nest[0][1], nest[1][0], nest[2]);
plog("n2", nest[1].join("+"));
plog("n3", nest.flat().join("|"));
plog("n4", nest.length, nest[1].length);

// --- mixed ternary / type-coercion edges ---
var mt = [true ? "str" : 42, false ? "str" : 42];
plog("t1", mt.join(","), typeof mt[0], typeof mt[1]);
plog("t2", typeof [], typeof {}, typeof null, typeof undefined);
plog("t3", "" == 0, "0" == 0, "" == "0", [] == 0, [[]] == 0, [1] == "1");
plog("t4", 1 < "2", "2" > 1, 2 >= "2", "abc" > null);
plog("t5", +true, +false, +"", +null, +[], +[3], +"a");
plog("t6", `${[1, 2]}`, `${{}}`, `${null}`, `${undefined}`, `${NaN}`);

// --- string edges ---
var s = "Hello Berry";
plog("s1", s.charAt(99), s.charCodeAt(99), s[99]);
plog("s2", s.indexOf("Berry"), s.indexOf("x"), s.lastIndexOf("l"), s.indexOf("l", 4));
plog("s3", s.slice(-5), s.substring(6, 11), s.at(-1));
plog("s4", "a,b,,c".split(",").length, "a,b,,c".split(",").join("-"));
plog("s5", "  hi  ".trim().length, "hi".padStart(5, "."), "hi".padEnd(5, "."));
plog("s6", "abc".replace(/b/g, "X"), "abc".replaceAll("b", "Y"));

// --- dynamic keys / for-in / in / delete (dk shapes) ---
var dk = { a: 1 };
dk["b"] = 2;
dk["c"] = "three";
plog("d1", dk.a, dk["b"], dk["c"], Object.keys(dk).join(","));
plog("d2", "a" in dk, "zz" in dk);
delete dk.b;
plog("d3", Object.keys(dk).join(","), dk.b, dk["b"]);
for (var k in dk) plog("d4", k, dk[k]);

// --- switch on strings/numbers, fallthrough ---
function sw(v) {
    switch (v) {
        case "a": return "alpha";
        case 1: return "one";
        case 2: case 3: return "few";
        default: return "other";
    }
}
plog("w1", sw("a"), sw(1), sw(2), sw(3), sw(9), sw(undefined));

// --- hybrid widening in a single object ---
var hw = { n: 1 };
hw.n = "text";
plog("h1", hw.n, typeof hw.n);
hw.n = 7;
plog("h2", hw.n, typeof hw.n);

// --- number formatting / precision edges ---
plog("f1", 0.1 + 0.2, (0.1 + 0.2) === 0.3);
plog("f2", 1e21, 1e-7, 5 / 3, 7 % 3, -7 % 3);
plog("f3", 9007199254740993, Number.MAX_SAFE_INTEGER + 1 === 9007199254740992);
plog("f4", parseInt("08"), parseFloat("3.5x"), Number("  42 "), Number("x"));

// --- undefined/null in mixed contexts ---
var un = [undefined, null, 0, "", NaN];
plog("u1", un.map(x => typeof x).join(","));
plog("u2", un.map(x => String(x)).join("|"));
plog("u3", un.filter(x => !x).length, un.filter(x => x === undefined).length);
plog("u4", un.join(","), un[0] ?? "fallback", un[1] ?? "fallback", un[2] ?? "fallback");
