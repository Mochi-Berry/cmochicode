var s = "Hello World";
console.log("inc", s.includes("World"));
console.log("st", s.startsWith("Hello"));
console.log("en", s.endsWith("World"));
console.log("sl", s.slice(0, 5));
console.log("rp", s.replace("World", "Berry"));
var parts = s.split(" ");
console.log("parts", parts);
console.log("len", parts.length);
