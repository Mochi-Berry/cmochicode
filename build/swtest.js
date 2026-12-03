function sw(v) {
  switch (v) {
    case "a": return "alpha";
    case 1: return "one";
    case 2: return "two";
    default: return "other";
  }
}
plog("w1", sw("a"), sw(1), sw(2), sw("z"));
