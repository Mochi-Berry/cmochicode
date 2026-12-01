let o={a(){return {b(){return "deep";}};}}; console.log(o.a().b(), o.z?.b?.());
