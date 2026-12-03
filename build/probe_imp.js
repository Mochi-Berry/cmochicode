import { readFileSync } from "fs";
import path from "path";
console.log(readFileSync("a.txt", "utf8").length);
