let b = new ArrayBuffer(8);
let dv = new DataView(b, 0, 8);
dv.setUint8(0, 42);
b.transfer();            // detaches b
try { console.log("byteLength=" + dv.byteLength); } catch (e) { console.log("byteLength THREW " + e.name + ": " + e.message); }
try { console.log("byteOffset=" + dv.byteOffset); } catch (e) { console.log("byteOffset THREW " + e.name + ": " + e.message); }
try { console.log("getUint8=" + dv.getUint8(0)); } catch (e) { console.log("getUint8 THREW " + e.name); }
