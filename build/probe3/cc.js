try { throw new Error("inner"); } catch (e) { console.log("caught:" + e.message); }
