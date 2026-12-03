function sw(v) {
  switch (v) {
    case "a": return "alpha";
    case 1: return "one";
    case 2: case 3: return "few";
    default: return "other";
  }
}
plog("w1", sw("a"), sw(1), sw(2), sw(3), sw("z"));
