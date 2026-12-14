#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <assert.h>
#include <error.h>
#include <clock.h>
#include <vmm.h>
#include <schedstat.h>

//lab5 function1：薄封装负责取参数，资源和权限检查由进程管理层完成。
static int sys_exit(uint64_t arg[]) { return do_exit((int)arg[0]); }
static int sys_fork(uint64_t arg[])
{
    return do_fork(0, current->tf->gpr.sp, current->tf);
}
static int sys_wait(uint64_t arg[]) { return do_wait((int)arg[0], (int *)arg[1]); }
static int sys_exec(uint64_t arg[])
{
    return do_execve((const char *)arg[0], (size_t)arg[1],
                     (unsigned char *)arg[2], (size_t)arg[3]);
}
static int sys_yield(uint64_t arg[]) { return do_yield(); }
static int sys_kill(uint64_t arg[]) { return do_kill((int)arg[0]); }
static int sys_getpid(uint64_t arg[]) { return current->pid; }
static int sys_putc(uint64_t arg[]) { cputchar((int)arg[0]); return 0; }
static int sys_pgdir(uint64_t arg[]) { print_pgdir(); return 0; }

static int sys_gettime(uint64_t arg[]) { return (int)(ticks * 10); }
static int sys_lab6_set_priority(uint64_t arg[])
{
    lab6_set_priority((uint32_t)arg[0]);
    return 0;
}
static int sys_sched_hint(uint64_t arg[])
{
    if (arg[0] == 0 || arg[0] > 1000000) return -E_INVAL;
    current->sched_expected_ticks = (uint32_t)arg[0];
    return 0;
}
static int sys_sched_stat(uint64_t arg[])
{
    struct sched_stat *out = (struct sched_stat *)arg[0];
    if (!user_mem_check(current->mm, (uintptr_t)out, sizeof(*out), 1))
        return -E_INVAL;
    out->cpu_ticks = current->cpu_ticks;
    out->dispatches = current->runs;
    out->wall_ticks = ticks;
    return 0;
}

static int (*syscalls[])(uint64_t arg[]) = {
    [SYS_exit]              sys_exit,
    [SYS_fork]              sys_fork,
    [SYS_wait]              sys_wait,
    [SYS_exec]              sys_exec,
    [SYS_yield]             sys_yield,
    [SYS_kill]              sys_kill,
    [SYS_getpid]            sys_getpid,
    [SYS_putc]              sys_putc,
    [SYS_pgdir]             sys_pgdir,
    [SYS_gettime]           sys_gettime,
    [SYS_lab6_set_priority] sys_lab6_set_priority,
    [SYS_sched_hint]        sys_sched_hint,
    [SYS_sched_stat]        sys_sched_stat,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))

//lab5 function1：拒绝越界编号及分发表中的空项。
void syscall(void)
{
    struct trapframe *tf = current->tf;
    uintptr_t number = tf->gpr.a0;
    uint64_t arg[] = {tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5};
    int ret = -E_INVAL;
    if (number < NUM_SYSCALLS && syscalls[number] != NULL)
        ret = syscalls[number](arg);
    tf->gpr.a0 = (intptr_t)ret;
}
