/* typeof */
console.log("t", typeof 1, typeof "a", typeof true, typeof undefined, typeof null, typeof {}, typeof []);

/* === never coerces across types; == does */
console.log("strict-num-str", 1 === "1", 1 === 1);
console.log("loose-num-str", 1 == "1", 1 == 1);

/* null and undefined: loosely equal to each other, never strictly */
console.log("nullish", null == undefined, null === undefined, null == null, undefined == undefined);

/* a bottom value is not equal to a number */
console.log("null-vs-num", null == 0, undefined == 0);

/* booleans coerce to numbers in a loose comparison */
console.log("bool-num", true == 1, true === 1, false == 0);

/* strings compare by content */
console.log("str", "a" == "a", "a" === "a", "a" != "b");

/* objects compare by identity, not by shape */
var o = { x: 1 };
var p = o;
console.log("obj", o === p, o === { x: 1 });

/* values that only exist at runtime */
var vals = [1, "1", true, null, undefined];
console.log("dyn", vals[0] == 1, vals[1] == 1, vals[2] === true, vals[3] == null, vals[4] == undefined);
