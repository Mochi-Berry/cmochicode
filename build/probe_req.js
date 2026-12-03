const fs = require("fs");
const path = require("path");
const x = fs.readFileSync("a.txt", "utf8");
console.log("len", x.length);
console.log("join", path.join("a", "b"));
