// nullish member access → catchable TypeError (matches node)
try { var x = null.foo; console.log("no-throw", x); } catch (e) { console.log("threw:", e.constructor.name, "|", e.name, "|", e.message); }
try { var y = ({}).missing; console.log("obj-missing", y === undefined); } catch (e) { console.log("threw:", e.name); }
try { var z = undefined.bar; console.log("no-throw", z); } catch (e) { console.log("threw:", e.name); }
try { var w = null; console.log(w == null); } catch (e) { console.log("threw:", e.name); }
console.log("DONE");
