function g(n){ return n < 0 ? "neg" : n === 0 ? "zero" : n < 10 ? "small" : "big"; }
console.log(g(-1), g(0), g(5), g(50));
console.log(true ? "a" : false ? "b" : "c");
