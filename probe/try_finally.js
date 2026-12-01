let r=0; try{ throw new Error("x"); } catch(e){ r=1; } finally { r=r+10; } console.log(r);
