/* RegExp literals: /pattern/flags box into a CmcRegexObj and feed the same
 * cmc_re_* engine the string .match/.replace paths already use. */
var re = /ab+c/g;
console.log("test", re.test("xabbbcx"));
console.log("replace", "abcabc".replace(/b/g, "Z"));
console.log("test2", /^\d+$/.test("12345"));
console.log("test3", /^\d+$/.test("12a45"));
