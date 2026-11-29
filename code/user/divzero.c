#include <stdio.h>
#include <ulib.h>

int zero;

int
main(void) {
    // C 的除零属于未定义行为，优化器可以消去除法；用真实指令检验 RISC-V 语义。
    int value;
    asm volatile("divw %0, %1, %2" : "=r"(value) : "r"(1), "r"(zero));
    cprintf("value is %d.\n", value);
    panic("FAIL: T.T\n");
}

