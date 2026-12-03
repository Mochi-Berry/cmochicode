#include <stdio.h>
#include "cmochicode_rt.h"
int main(void){ printf("[%g][%g][%g][%g][%g][%g][%g][%g]\n",
  mochi_str_to_num("  42 "), mochi_str_to_num("42"), mochi_str_to_num("abc"),
  mochi_str_to_num(""), mochi_str_to_num("12abc"), mochi_str_to_num("1e3"),
  mochi_str_to_num("  7"), mochi_str_to_num("-3.5x")); return 0; }
