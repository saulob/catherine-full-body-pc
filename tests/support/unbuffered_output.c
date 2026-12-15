#include <stdio.h>
#include <stdlib.h>

/* The runners set the variable: a test that crashes must not take its buffered output with it. */
__attribute__((constructor)) static void unbuffered_output(void)
{
    if (getenv("CFB_TEST_UNBUFFERED")) setvbuf(stdout, NULL, _IONBF, 0);
}
