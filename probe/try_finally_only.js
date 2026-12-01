function f(){ let r=0; try { r=1; } finally { r+=10; } return r; } console.log(f());
