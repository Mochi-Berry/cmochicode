/* RegExp literals: /pattern/flags are boxed CT_MOCHI_VAL values (like the
 * builtin constructors); .test/.match/.replace dispatch off the RegExp
 * struct_name at compile time. Both inline literals and variables holding a
 * regex work — the optimizer must never fold a regex into a plain string. */
var re = /ab+c/g;
console.log("test", re.test("xabbbcx"));
console.log("replace", "abcabc".replace(/b/g, "Z"));
console.log("test2", /^\d+$/.test("12345"));
console.log("test3", /^\d+$/.test("12a45"));
var digits = /^\d+$/;
console.log("var-digits", digits.test("42"));
console.log("var-alnum", digits.test("4a2"));
/* bracket classes: ranges, lists, negation, escapes inside the class */
console.log("cls-range", /^[a-z]+$/.test("hello"));
console.log("cls-list", /[abc]/.test("zebra"));
console.log("cls-neg", /[^0-9]+$/.test("abc"));
console.log("cls-digits", /^[0-9]+$/.test("90210"));
var mixed = /^[a-f0-9x-]+$/;
console.log("cls-mixed-hex", mixed.test("dead-beef-42"));
console.log("cls-mixed-bad", mixed.test("deadgolf"));
/* alternation inside a group (the one top-level | is not supported) */
console.log("alt-basic", /(a|b)+/.test("abba"));
console.log("alt-nomatch", /(a|b)+/.test("xyz"));
console.log("alt-word", /^(cat|dog)s?$/.test("cats"));

/* alternation backtracks into the next branch when the continuation fails */
console.log("alt-first-only", /(ab|a)b/.test("ab"));      /* true: ab|a then b */
console.log("alt-second", /(a|ab)c/.test("abc"));          /* true: a|ab then c */
console.log("alt-cc", /((ab|a)c)+/.test("acabc"));         /* true: nested */
console.log("alt-tail", /a(b|cd)+$/.test("acdbcd"));       /* true: quant+alt */
var caps = "y2z".match(/(x|y)(1|2)/);
console.log("alt-caps", caps[0], caps[1], caps[2]);          /* y2 y 2 */
console.log("alt-greedy", "xabbay".match(/(a|b)+/)[0]);    /* abba */
console.log("alt-rep", /(a|b)+c/.test("abbc"));            /* true */
console.log("alt-quant-x", /^(a+)x$/.test("aaax"));        /* true: reps still greedy */