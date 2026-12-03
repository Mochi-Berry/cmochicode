#include <stdio.h>
#include <math.h>
int main(void){
    printf("t1 start\n"); fflush(stdout);
    int a = !isnan(4);
    printf("t2 isnan-int ok a=%d\n", a); fflush(stdout);
    int b = (4 == floor(4));
    printf("t3 floor ok b=%d\n", b); fflush(stdout);
    double d = 4.0;
    int c = (!isnan(d) && d == floor(d));
    printf("t4 double ok c=%d\n", c); fflush(stdout);
    return 0;
}