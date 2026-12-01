let o={_v:1, get v(){return this._v+1;}, set v(n){this._v=n;}}; o.v=10; console.log(o.v);
