function s(a, b, c) { return a + b + c; }
console.log("sum", s(...[1, 2, 3]));
var nums = [10, 20, 30];
console.log("sum2", s(nums[0], nums[1], nums[2]));
