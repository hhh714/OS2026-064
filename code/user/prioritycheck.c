#include <ulib.h>
#include <stdio.h>

int main(void)
{
    int pids[3];
    lab6_setpriority(9);
    unsigned release = gettime_msec() / 10 + 100;
    for (int i = 0; i < 3; i++) {
        pids[i] = fork();
        assert(pids[i] >= 0);
        if (pids[i] == 0) {
            while (gettime_msec() / 10 < release) yield();
            struct sched_stat begin, now;
            assert(sched_getstat(&begin) == 0);
            do {
                for (volatile int work = 0; work < 200; work++) { }
                assert(sched_getstat(&now) == 0);
            } while (now.cpu_ticks - begin.cpu_ticks < 4);
            exit(40 + i);
        }
    }
    struct sched_stat before, after;
    assert(sched_getstat(&before) == 0);
    assert(before.wall_ticks < release);
    // 三个高优先级孩子仍在等待；降低优先级后不应再偷跑剩余时间片。
    lab6_setpriority(1);
    assert(sched_getstat(&after) == 0);
    assert(after.wall_ticks >= release + 12);
    for (int i = 0; i < 3; i++) {
        int status;
        assert(waitpid(pids[i], &status) == 0 && status == 40 + i);
    }
    cprintf("prioritycheck pass.\n");
    return 0;
}
