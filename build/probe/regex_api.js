console.log(/\d+/.test("abc123"), /^\d+$/.test("12a"));
console.log("a1b2c3".replace(/\d/g, "#"));
console.log("a1b2".split(/\d/).join(","));
const m = "year 2024".match(/(\d{4})/);
console.log(m ? m[1] : "none");
