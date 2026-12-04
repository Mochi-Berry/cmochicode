console.log(JSON.stringify(Array.from([1, 2, 3], x => x * 2)));
console.log(JSON.stringify(Array.from({ length: 3 }, (_, i) => i * 2)));
console.log(JSON.stringify(Array.from({ length: 2 })));
console.log(JSON.stringify(Array.from("abc")));
