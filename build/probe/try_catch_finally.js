
let out = [];
function run() {
  try {
    out.push("t");
    throw new Error("boom");
  } catch (e) {
    out.push("c:" + e.message);
  } finally {
    out.push("f");
  }
}
run();
console.log(out.join("|"));
