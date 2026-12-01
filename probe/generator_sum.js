function* g(n){for(let i=0;i<n;i++)yield i*i;} let t=0; for(let v of g(4)) t+=v; console.log(t);
