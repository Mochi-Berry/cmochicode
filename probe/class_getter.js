class A{ constructor(){this._v=9;} get v(){return this._v;} set v(n){this._v=n*2;} } let a=new A(); a.v=5; console.log(a.v);
