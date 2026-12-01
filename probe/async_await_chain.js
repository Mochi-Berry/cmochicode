async function g(){return 5;} async function f(){let a=await g(); let b=await g(); console.log(a+b);} f();
