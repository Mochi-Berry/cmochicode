function* g(){yield 1; yield 2;} let it=g(); console.log(it.next().value, it.next().value);
