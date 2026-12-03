function mk(){ let c = 0; return { inc(){ return ++c; }, get(){ return c; } }; }
const a = mk(), b = mk();
a.inc(); a.inc(); b.inc();
console.log(a.get(), b.get());
