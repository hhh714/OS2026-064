#include <defs.h>
#include <unistd.h>
#include <stdarg.h>
#include <syscall.h>

// 明确传入五个参数，避免读取不存在的可变参数，也避免 sd 覆盖 32 位 int。
static inline int
syscall(uintptr_t num, uintptr_t x1, uintptr_t x2, uintptr_t x3,
        uintptr_t x4, uintptr_t x5) {
    register uintptr_t a0 asm("a0") = num;
    register uintptr_t a1 asm("a1") = x1;
    register uintptr_t a2 asm("a2") = x2;
    register uintptr_t a3 asm("a3") = x3;
    register uintptr_t a4 asm("a4") = x4;
    register uintptr_t a5 asm("a5") = x5;
    asm volatile("ecall" : "+r"(a0)
                 : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5) : "memory");
    return (int)a0;
}

int
sys_exit(int64_t error_code) {
    return syscall(SYS_exit, error_code, 0, 0, 0, 0);
}

int
sys_fork(void) {
    return syscall(SYS_fork, 0, 0, 0, 0, 0);
}

int
sys_wait(int64_t pid, int *store) {
    return syscall(SYS_wait, pid, (uintptr_t)store, 0, 0, 0);
}

int
sys_exec(const char *name, size_t len, unsigned char *binary, size_t size) {
    return syscall(SYS_exec, (uintptr_t)name, len, (uintptr_t)binary, size, 0);
}

int
sys_yield(void) {
    return syscall(SYS_yield, 0, 0, 0, 0, 0);
}

int
sys_kill(int64_t pid) {
    return syscall(SYS_kill, pid, 0, 0, 0, 0);
}

int
sys_getpid(void) {
    return syscall(SYS_getpid, 0, 0, 0, 0, 0);
}

int
sys_putc(int64_t c) {
    return syscall(SYS_putc, c, 0, 0, 0, 0);
}

int
sys_pgdir(void) {
    return syscall(SYS_pgdir, 0, 0, 0, 0, 0);
}


int sys_gettime(void) { return syscall(SYS_gettime, 0, 0, 0, 0, 0); }
void sys_lab6_set_priority(uint64_t p) { syscall(SYS_lab6_set_priority, p, 0, 0, 0, 0); }
int sys_sched_hint(uint32_t ticks) { return syscall(SYS_sched_hint, ticks, 0, 0, 0, 0); }
int sys_sched_stat(struct sched_stat *out) { return syscall(SYS_sched_stat, (uintptr_t)out, 0, 0, 0, 0); }
