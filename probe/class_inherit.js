class A{ constructor(x){this.x=x;} who(){return "A"+"+x"+this.x;} } class B extends A{ constructor(x){super(x);} who(){return "B/"+"super="+super.who();} } console.log(new B(3).who());
