#include <stdio.h>
#include <math.h>
int main(void){
  printf("a=%d\n", (int)!isnan(4));
  printf("b=%d\n", (int)((4.0) == floor(4.0)));
  printf("c=%d\n", (int)(!isnan(4) && (4) == floor(4)));
  double d = 4.0;
  printf("d=%d\n", (int)(!isnan(d) && d == floor(d)));
  printf("e=%d\n", (int)(!isnan(4.0) && (4.0) == floor(4.0)));
  return 0;
}