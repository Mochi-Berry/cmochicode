
function kind(n) {
  switch (n) {
    case 1: return "one";
    case 2: return "two";
    default: return "many";
  }
}
console.log(kind(1), kind(2), kind(9));
