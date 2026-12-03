#include <stdio.h>
#include <ulib.h>

int zero;

// lab5修改 避免除以零被编译器优化 -- thc
int
main(void) {
    // cprintf("value is %d.\n", 1 / zero);
    // panic("FAIL: T.T\n");
    int one = 1;
    int quotient;

    asm volatile(
        "divw %0, %1, %2"
        : "=r"(quotient)
        : "r"(one), "r"(zero)
    );

    cprintf("value is %d.\n", quotient);
}
