#include <stdio.h>
#include <math.h>
int main(void){
    printf("t1 start\n"); fflush(stdout);
    int a = !isnan((double)4);
    printf("t2 isnan-cast ok a=%d\n", a); fflush(stdout);
    int b = (4 == floor(4));
    printf("t3 floor-int ok b=%d\n", b); fflush(stdout);
    double d = 4.0;
    int c = (!isnan(d) && d == floor(d));
    printf("t4 double ok c=%d\n", c); fflush(stdout);
    printf("t5 end\n"); fflush(stdout);
    return 0;
}