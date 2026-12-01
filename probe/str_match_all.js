let s="a1b2"; let r=[...s.matchAll(/[a-z](\d)/g)]; console.log(r.length, r[0][1]);
