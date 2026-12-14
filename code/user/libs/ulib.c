#include <defs.h>
#include <syscall.h>
#include <stdio.h>
#include <ulib.h>
#include <string.h>
#include <error.h>

void
exit(int error_code) {
    sys_exit(error_code);
    cprintf("BUG: exit failed.\n");
    while (1);
}

int
fork(void) {
    return sys_fork();
}

// Lab5 尚无文件系统，exec 接收内存中的 ELF 映像，而不是磁盘文件路径。
int
exec(const char *name, unsigned char *binary, size_t size) {
    if (name == NULL) return -E_INVAL;
    return sys_exec(name, strlen(name), binary, size);
}

int
wait(void) {
    return sys_wait(0, NULL);
}

int
waitpid(int pid, int *store) {
    return sys_wait(pid, store);
}

void
yield(void) {
    sys_yield();
}

int
kill(int pid) {
    return sys_kill(pid);
}

int
getpid(void) {
    return sys_getpid();
}

//print_pgdir - print the PDT&PT
void
print_pgdir(void) {
    sys_pgdir();
}


unsigned int gettime_msec(void) { return (unsigned int)sys_gettime(); }
void lab6_setpriority(uint32_t priority) { sys_lab6_set_priority(priority); }
int sched_hint(uint32_t ticks) { return sys_sched_hint(ticks); }
int sched_getstat(struct sched_stat *out) { return sys_sched_stat(out); }
