// gaps7_from.js — Array.from: mapFn applied, array-like {length}, string source
console.log(JSON.stringify(Array.from([1, 2, 3], x => x * 2)));
console.log(JSON.stringify(Array.from({ length: 3 }, (_, i) => i * 2)));
console.log(JSON.stringify(Array.from("abc")));
console.log(JSON.stringify(Array.from({ length: 4 }, (_, i) => i + 1)));
console.log(Array.from({ length: 2 }).length);
console.log(Array.from([10, 20]).join("|"));
console.log(Array.from("abc", c => c + c).join(""));
console.log("DONE");
