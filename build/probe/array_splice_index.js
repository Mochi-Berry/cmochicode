
const a = [1, 2, 3, 4, 5];
const r = a.splice(1, 2);
console.log(r.join(","), a.join(","), a.indexOf(5), a.lastIndexOf(3));
